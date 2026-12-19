from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from contextlib import nullcontext

import numpy as np

from channelize import cut, wav

ROOT = Path(__file__).resolve().parent
BGAN = ROOT / 'DecBGAN'
DEFAULT_SATDUMP = Path(os.environ.get('SATDUMP_EXE', 'satdump.exe'))


def crc_residue(data):
    state = 0xffff
    for byte in data:
        state ^= byte
        for _ in range(8):
            state = (state >> 1) ^ (0x8408 if state & 1 else 0)
    return state


def bgan_bulletins(npz_path):
    sys.path.insert(0, str(BGAN))
    from bgan import bulletin
    with np.load(npz_path, allow_pickle=False) as data:
        starts = np.r_[0, np.cumsum(data['lens'])]
        out = []
        accepted = 0
        for i in np.flatnonzero(data['block'] == 0):
            bits = data['bits'][starts[i]:starts[i + 1]]
            b = np.packbits(bits).tobytes()
            # ETSI TS 102 744-3-1 Figure 5.22, broadcast PDU with length.
            if len(b) < 11 or b[0] & 0xf8 != 0xc8:
                continue
            end = 2 + b[1] + 2
            if end < 11 or end > len(b) or crc_residue(b[:end]) != 0xf0b8:
                continue
            info = bulletin.parse(bits[:(end-2)*8])
            item = dict(recording_frame=int(data['frame'][i]), frame_number=info.frame_no,
                        spot_beam_id=info.spot_beam_id, rnc_id=info.rnc_id,
                        bct_id=info.bct_id, network_version=info.net_ver,
                        forward_bearer=info.f_bearer, pdu_octets=end)
            # Remaining broadcast types also use this header. Classify BulletinBoards by
            # its assigned SDU marker and the observed advancing frame counter.
            if b[3] & 0x58 == 0x08:
                out.append(item)
            accepted += 1
        if out:
            offsets = {}
            for index, item in enumerate(out):
                offset = (item['frame_number'] - item['recording_frame']) % 4096
                offsets.setdefault(offset, []).append(index)
            best = max(offsets.values(), key=len)
            out = ([out[i] for i in best] if len(best) >= 2 else [])
        return dict(fec_blocks=int(len(data['block'])), broadcast_pdus_crc_ok=accepted,
                    bulletin_boards=out)


def command(args):
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    frequency = args.channel - args.center
    if abs(frequency) >= args.rate / 2:
        raise ValueError('Selected channel is outside the recording.')
    scratch = nullcontext(out) if args.staged else tempfile.TemporaryDirectory(prefix='inmarsat_', dir=out)
    with scratch as tmp:
        tmp = Path(tmp)
        if args.mode == 'bgan':
            decoder = BGAN / 'tools' / 'decode_wav.py'
            if not decoder.is_file() or not any((BGAN / 'annex').glob('*AnnexC1*')):
                raise FileNotFoundError('DecBGAN with the ETSI Annex C tables is required.')
            rate = next((n for n in (500000, 400000, 375000, 320000, 300000, 250000)
                         if args.rate % n == 0), None)
            if rate is None or abs(frequency) + 105000 >= args.rate / 2:
                raise ValueError('BGAN needs input guard bandwidth and a supported output rate.')
            path = tmp / 'channel.wav'
            wav(args.input, args.rate, frequency, rate, 105000, args.seconds, path)
            binary = out / 'bgan_fec_blocks.bin'
            with open(out / 'decode.log', 'wb') as log:
                subprocess.run([sys.executable, '-u', str(decoder), str(path),
                                '--out', str(binary), '--ntau', '4',
                                '--jobs', str(args.jobs)],
                               cwd=BGAN, check=True, stdout=log, stderr=subprocess.STDOUT,
                               env={**os.environ, 'BGAN_NO_UPDATE_CHECK': '1'})
            report = bgan_bulletins(binary.with_suffix('.npz'))
            (out / 'broadcast.json').write_text(json.dumps(report,indent=2),encoding='utf-8')
            print(f"{report['fec_blocks']} FEC blocks, "
                  f"{len(report['bulletin_boards'])} CRC-verified BulletinBoards")
        else:
            satdump = args.satdump.resolve()
            if not satdump.is_file():
                raise FileNotFoundError(satdump)
            rate = next((n for n in (25000, 48000, 24000, 20000, 12000, 10000)
                         if args.rate % n == 0), None)
            if rate is None:
                raise ValueError('Input sample rate must have a supported integer decimation.')
            path = tmp / 'channel.cs16'
            with path.open('wb') as stream:
                for v in cut(args.input, args.rate, frequency, rate, 1650, args.seconds):
                    np.clip(np.round(v.view(np.float32) * 16), -32768, 32767).astype('<i2').tofile(stream)
            with open(out / 'decode.log', 'wb') as log:
                subprocess.run([str(satdump), 'inmarsat_std_c','baseband',str(path),str(out),
                                '--samplerate',str(rate),'--baseband_format','cs16'],
                               cwd=satdump.parent, check=True, stdout=log, stderr=subprocess.STDOUT)
            print(f"{len(list(out.rglob('*.json')))} Inmarsat-C JSON files")


def main():
    p = argparse.ArgumentParser(description='Offline Inmarsat recording decoder')
    p.add_argument('mode', choices=('bgan','stdc'))
    p.add_argument('input', type=Path, help='Little-endian interleaved I/Q CS16')
    p.add_argument('--rate', type=int, required=True, help='Input complex sample rate in Hz')
    p.add_argument('--center', type=int, required=True, help='Input center frequency in Hz')
    p.add_argument('--channel', type=int, required=True, help='Observed channel frequency in Hz')
    p.add_argument('--output', type=Path, required=True, help='New output directory')
    p.add_argument('--seconds', type=float)
    p.add_argument('--jobs', type=int, default=4)
    p.add_argument('--staged', action='store_true', help=argparse.SUPPRESS)
    p.add_argument('--satdump', type=Path, default=DEFAULT_SATDUMP)
    args = p.parse_args()
    if args.rate<=0 or args.jobs<1 or (args.seconds is not None and args.seconds<=0):
        p.error('Sample rate, jobs and optional duration must be positive.')
    if not args.input.is_file() or args.input.stat().st_size<4 or args.input.stat().st_size%4:
        p.error('Input must be a nonempty, aligned CS16 capture.')
    if args.output.exists() and (not args.output.is_dir() or any(args.output.iterdir())):
        p.error('Output directory already has content.')
    try:
        command(args)
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        p.exit(1, f'{exc}\n')


if __name__=='__main__':
    main()
