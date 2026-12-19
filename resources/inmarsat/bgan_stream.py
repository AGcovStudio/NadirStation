"""Streaming receive path for ETSI BGAN F80T4.5X-8B."""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
from fractions import Fraction
import json
from pathlib import Path
import sys
import time

import numpy as np
from scipy import fft, signal

from inmarsat_decode import BGAN, crc_residue

sys.path[:0] = [str(BGAN), str(BGAN / 'tools')]
import decode_wav as codec
from bgan import bulletin, mod, spec, tx

RATE = 151200
SPS = 4
FRAME = 12096
SPAN = FRAME * SPS
PILOTS = np.arange(176, FRAME, 137)
LEVELS = tuple(spec.LEVELS_F80T45X8B)
WORDS = np.array([[1 - 2 * int(b) for b in f'{int(spec.UNIQUE_WORDS[l], 16):040b}']
                  for l in LEVELS], dtype='f')
DIFF = WORDS[:, 1:] * WORDS[:, :-1]


def emit(obj):
    print(json.dumps(obj, separators=(',', ':'), allow_nan=False), flush=True)


def emit_spectrum(iq, rate, center):
    """Send a small averaged spectrum for the station and Inmarsat pages."""
    nfft = 2048
    if len(iq) < nfft:
        return
    count = min(4, max(1, len(iq) // nfft))
    starts = np.linspace(0, len(iq) - nfft, count, dtype=np.int64)
    window = np.hanning(nfft).astype('f')
    frames = np.stack([iq[int(start):int(start) + nfft] for start in starts])
    bins = np.fft.fftshift(np.fft.fft(frames * window, axis=1), axes=1)
    power = np.mean(np.abs(bins) ** 2, axis=0).reshape(512, 4).mean(axis=1)
    db = 10.0 * np.log10(np.maximum(power, 1e-20))
    emit({'type': 'spectrum', 'sample_rate': rate, 'center_hz': center,
          'db': np.round(db, 1).tolist()})


def avp_name(value):
    """Short names for the ETSI TS 102 744-3-1 BCt AVP types."""
    exact = {
        1: 'Forward QoS control', 5: 'Type-0 QoS',
        8: 'Timing correction', 9: 'Timing correction',
        10: 'Return channel number', 11: 'Return channel number',
        16: 'Return bearer type', 17: 'Q-difference', 19: 'Sleep mode',
        24: 'Slot-size control', 25: 'Sub-band frequency offset',
        28: 'Primary bearer', 29: 'Primary bearer', 30: 'Primary bearer', 31: 'Primary bearer',
        32: 'Minimum reservation wait', 33: 'Beam information',
        42: 'Sub-band frequency-offset change', 45: 'Sub-band frequency-offset change',
        89: 'Initial reference level', 90: 'Initial reference level', 91: 'Initial reference level',
        92: 'Initial reference level', 93: 'Initial reference level', 94: 'Initial reference level',
        95: 'Initial reference level', 152: 'Received signal quality',
        168: 'Leap-second information', 169: 'Satellite location', 170: 'Access control',
        171: 'GPS policy information', 172: 'Satellite state vectors', 173: 'Satellite location',
        183: 'Initial reference-level set', 184: 'Return-link reference level',
        185: 'Return-link reference level', 188: 'Initial reference level and maximum code rate',
        189: 'Maximum return code rate', 191: 'Return-link reference-level set',
        200: 'Maximum delay and delay range', 208: 'Reference-level acknowledgement',
        212: 'UTC date and time', 217: 'TM payload position',
        233: 'Randomised initial-access delay', 237: 'Intermodulation test information',
        242: 'PLMN/network operator information', 243: 'PLMN/network operator information',
    }
    if value in exact:
        return exact[value]
    if 144 <= value <= 151:
        return 'Forward bearer FEC rate per block'
    if 80 <= value <= 87:
        return 'Minimum continuous-status delay'
    if 96 <= value <= 103:
        return 'Forward-carrier loss control'
    if 40 <= value <= 47:
        return 'Allocation size'
    if 56 <= value <= 63:
        return 'Fractional peak data volume'
    if 64 <= value <= 71:
        return 'Status acknowledgement control'
    if 72 <= value <= 79:
        return 'Report control'
    if 104 <= value <= 111:
        return 'Randomising control'
    if 112 <= value <= 119:
        return 'Reservation wait multiplier'
    if 120 <= value <= 127:
        return 'Common-signalling retry control'
    if 128 <= value <= 135:
        return 'RNC identifier parameter'
    if 160 <= value <= 167:
        return 'Signal-quality measurement interval'
    if 176 <= value <= 179:
        return 'Initial random-access burst'
    if 192 <= value <= 199:
        return 'Timing-correction update interval'
    if 248 <= value <= 255:
        return 'Network-access system information'
    return ''


def broadcast(bits, index):
    data = np.packbits(bits).tobytes()
    if len(data) < 11 or data[0] & 0xf8 != 0xc8:
        return None
    end = 4 + data[1]
    if end < 11 or end > len(data) or crc_residue(data[:end]) != 0xf0b8:
        return None
    result = dict(frame=index, size=end, hex=data[:end].hex())
    if data[2] == 0xc1 and data[3] & 0x58 == 0x08:
        item = bulletin.parse(bits[:(end - 2) * 8])
        result.update(frame_number=item.frame_no, rnc_id=item.rnc_id, beam=item.spot_beam_id,
                      bct=item.bct_id, network_version=item.net_ver, bearer=item.f_bearer)
        result['avps'] = [
            {'type': int(a.type), 'length': int(a.param_len), 'hex': a.value.hex(),
             'name': avp_name(int(a.type))}
            for a in item.avps
        ]
        rates = item.code_rate_avp()
        if rates:
            result['fec_rates'] = [{'modulation_index_increase': int(mii),
                                    'block': int(block), 'level': str(level)}
                                   for mii, block, level in rates]
    return result


def acquire(x):
    # Differential sync tolerates residual tuning error without a CFO grid.
    x = x[::2]
    half_span = SPAN // 2
    count = (len(x) - 80) // half_span
    if count < 2:
        return None
    n = count * half_span
    differential = x[2:] * x[:-2].conj()
    kernel = np.zeros((len(DIFF), 77), 'f')
    kernel[:, ::2] = DIFF[:, ::-1]
    length = fft.next_fast_len(len(differential) + 76)
    spectrum = fft.fft(differential, length)
    ft = fft.fft(kernel, length, axis=1)
    score = fft.ifft(ft * spectrum, axis=1)[:, 76:76 + n].real
    raw = np.abs(differential)**2
    powers = [np.r_[0., np.cumsum(raw[phase::2], dtype='d')] for phase in (0, 1)]
    energy = np.empty(n)
    for phase, accum in enumerate(powers):
        energy[phase::2] = accum[39:39 + n // 2] - accum[:n // 2]
    norm = np.sqrt(39 * np.maximum(energy, 1e-16))
    folded = np.median((score.max(axis=0) / norm).reshape(count, half_span), axis=0)
    pos = int(np.argmax(folded))
    return 2 * pos if folded[pos] >= .43 else None


class Channel:
    def __init__(self, fc, rate, center, output, all_blocks):
        self.fc = fc
        self.rate = rate
        self.offset = (fc - center) / rate
        self.ratio = Fraction(RATE * SPS, rate)
        self.filter = tx.rrc(.25, SPS, 12).astype('f')
        self.oscillators = {}
        self.next = None
        self.last_frame = -SPAN
        self.missed = 0
        self.cfo = None
        self.raw = (output / f'{fc}_fec.bin').open('wb')
        self.log = (output / f'{fc}_broadcast.jsonl').open('w', encoding='utf8')
        self.stats = (output / f'{fc}_metrics.jsonl').open('w', encoding='utf8')
        self.full = all_blocks
        self.frames = self.fec = self.crc = 0
        self.board_offset = None
        self.board_history = {}

    def close(self):
        self.raw.close()
        self.log.close()
        self.stats.close()

    def make_signal(self, x, start):
        if len(x) not in self.oscillators:
            osc = np.exp(-2j * np.pi * self.offset * np.arange(len(x))).astype('F')
            if len(self.oscillators) >= 3:
                self.oscillators.clear()
            self.oscillators[len(x)] = osc
        mixed = x * self.oscillators[len(x)] * np.complex64(np.exp(-2j * np.pi * (self.offset * start % 1)))
        down = signal.resample_poly(mixed, self.ratio.numerator, self.ratio.denominator)
        return signal.fftconvolve(down, self.filter, mode='same')

    def demod(self, x, start, final=False):
        y = self.make_signal(x, start)
        origin = round(start * RATE * SPS / self.rate)
        tail = 0 if final else SPS * 48
        lag = np.arange(40)
        if self.next is None:
            pos = acquire(y)
            if pos is None:
                return []
            self.cfo = None
            self.next = origin + pos
            while self.next < self.last_frame + int(.75 * SPAN):
                self.next += SPAN
        while self.next < origin + 24:
            self.next += SPAN
        frames = []
        while self.next + SPAN + tail + 24 < origin + len(y):
            loc = self.next - origin
            offsets = loc + np.arange(-20, 21)
            sample = y[offsets[:, None] + SPS * lag]
            if self.cfo is None:
                d = sample[:, 1:] * sample[:, :-1].conj()
                score = np.abs(d @ DIFF.T) / np.sqrt(39 * np.maximum(1e-16, np.sum(abs(d)**2, axis=1, keepdims=True)))
            else:
                cw = WORDS * np.exp(2j * np.pi * self.cfo / RATE * lag).astype('F')
                score = np.abs(sample @ cw.conj().T) / np.sqrt(40 * np.maximum(1e-16, np.sum(abs(sample)**2, axis=1, keepdims=True)))
            i, k = np.unravel_index(score.argmax(), score.shape)
            if score[i, k] < (.43 if self.cfo is None else .61):
                self.next += SPAN
                self.missed += 1
                if self.missed >= 3:
                    self.next = None
                    self.cfo = None
                    break
                continue
            pos = int(offsets[i])
            ref = sample[i] * WORDS[k]
            coarse = 0 if self.cfo is None else self.cfo
            angle = np.angle(np.vdot(ref[:20], ref[20:]) * np.exp(-2j * np.pi * coarse * 20 / RATE))
            self.cfo = float(coarse + angle * RATE / (2 * np.pi * 20))
            symbols = y[pos:pos + SPAN:SPS]
            symbols = symbols * np.exp(-2j * np.pi * self.cfo / RATE * np.arange(FRAME)).astype('F')
            absolute = pos + origin
            self.last_frame = absolute
            self.next = absolute + SPAN
            self.missed = 0
            frames.append((absolute, symbols, LEVELS[k]))
        return frames

    def consume(self, frames, pool):
        last = None
        for frame, result in zip(frames, pool.map(self.decode, frames)):
            absolute, symbols, uw = frame
            if self.frames == 0:
                self.frame0 = absolute
            self.frames += 1
            index = round((absolute - self.frame0) / SPAN)
            for block, bits in result:
                self.fec += 1
                packed = np.packbits(bits)
                # Record header is frame index, FEC block number, bit length in big endian.
                self.raw.write(index.to_bytes(8, 'big') + bytes((block,)) + len(bits).to_bytes(2, 'big') + packed.tobytes())
                if block != 0:
                    continue
                packet = broadcast(bits, index)
                if packet is None:
                    continue
                self.crc += 1
                packet.update(type='packet', hz=self.fc, coding=uw)
                if 'frame_number' in packet:
                    offset = (packet['frame_number'] - index) % 4096
                    previous = self.board_history.get(offset)
                    self.board_history[offset] = index
                    self.board_history = {k:v for k,v in self.board_history.items() if index-v <= 128}
                    if previous is not None and 0 < index-previous <= 128:
                        self.board_offset = offset
                    if self.board_offset != offset:
                        for field in ('frame_number','rnc_id','beam','bct','network_version','bearer',
                                      'avps','fec_rates'):
                            packet.pop(field, None)
                    else:
                        packet['board_confirmed'] = True
                self.log.write(json.dumps(packet, separators=(',', ':')) + '\n')
                emit(packet)
            last = symbols
        self.raw.flush()
        self.log.flush()
        metrics = dict(type='carrier', hz=self.fc, locked=bool(frames), frames=self.frames,
                       fec=self.fec, crc=self.crc)
        if last is not None:
            pilots = last[PILOTS]
            phase = np.polyfit(PILOTS, np.unwrap(np.angle(pilots)), 1)
            aligned = pilots * np.exp(-1j * np.polyval(phase, PILOTS))
            gain = np.mean(aligned)
            if abs(gain) > 1e-8:
                err = np.mean(abs(aligned - gain)**2)
                snr = 10 * np.log10((abs(gain)**2 / 1.8) / max(err, 1e-12))
                if np.isfinite(snr):
                    metrics['snr'] = round(float(snr), 1)
                ix = np.arange(50, FRAME, 39)
                pts = last[ix] * np.exp(-1j*np.polyval(phase, ix)) / gain * (.949+.949j)
                metrics['points'] = np.column_stack((pts.real, pts.imag)).round(4).tolist()
        summary = {key: value for key, value in metrics.items() if key != 'points'}
        self.stats.write(json.dumps(summary) + '\n')
        self.stats.flush()
        emit(metrics)

    def decode(self, frame):
        _, symbols, level = frame
        if self.full:
            result = codec.decode_frame(symbols, 0, codec.LevelPredictor(uw_level=level), .70, None, True)
            return [(b, bits) for b, _level, _ag, bits, _snippet in result]
        block = codec.prepare(symbols, 0, 0)
        bits, agreement, _ = codec.decode_block(block, level)
        return [(0, mod.descramble(bits))] if agreement >= .70 else []


def main():
    p = argparse.ArgumentParser()
    p.add_argument('--input', type=Path)
    p.add_argument('--rate', type=int, required=True)
    p.add_argument('--center', type=int, required=True)
    p.add_argument('--carrier', type=int, nargs='+', required=True)
    p.add_argument('--output', type=Path, required=True)
    p.add_argument('--all-blocks', action='store_true')
    p.add_argument('--pace', action='store_true')
    args = p.parse_args()
    if any(abs(hz - args.center) + 105000 >= args.rate / 2 for hz in args.carrier):
        p.error('Each carrier requires 105 kHz of guard bandwidth inside the input.')
    args.output.mkdir(parents=True, exist_ok=True)
    # Load the tables and compile the Turbo kernel before the producer starts.
    tx.tables('L3')
    codec.decode_block(np.ones(1496, dtype='F'), 'L3')
    tick = time.perf_counter()
    feeds = [Channel(hz, args.rate, args.center, args.output, args.all_blocks) for hz in args.carrier]
    source = args.input.open('rb') if args.input else sys.stdin.buffer
    tag = '<i2' if args.input else '<f4'
    item = np.dtype(tag).itemsize * 2
    span = round(args.rate * .32)
    overlap = round(args.rate * .16)
    history = np.empty(0,'F')
    total = 0
    emit({'type':'ready'})
    try:
        with ThreadPoolExecutor(max_workers=6) as workers:
            while True:
                data = source.read(span * item)
                if not data:
                    if len(history):
                        for c in feeds:
                            tail = c.demod(history, total - len(history), final=True)
                            if tail:
                                c.consume(tail, workers)
                    break
                raw = np.frombuffer(data[:len(data)//item*item],tag).reshape(-1,2)
                x = raw[:,0].astype('f') + 1j * raw[:,1].astype('f')
                if args.input:
                    emit_spectrum(x, args.rate, args.center)
                offset = total - len(history)
                total += len(x)
                combined = np.concatenate((history, x))
                last = len(x)<span
                for c in feeds:
                    c.consume(c.demod(combined, offset, final=last), workers)
                history = combined[-overlap:]
                if args.pace:
                    time.sleep(max(0, tick+total/args.rate-time.perf_counter()))
                if last:
                    break
    finally:
        for c in feeds:
            c.close()
        if args.input:
            source.close()
    emit({'type':'done', 'seconds':round(total/args.rate,4),
          'wall':round(time.perf_counter()-tick,4)})


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, ImportError) as error:
        emit({'type':'error', 'message':str(error)})
        raise SystemExit(1)
