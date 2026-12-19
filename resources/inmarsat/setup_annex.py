from io import BytesIO
from pathlib import Path
from urllib.request import urlopen
from zipfile import ZipFile

URL = ('https://www.etsi.org/deliver/etsi_ts/102700_102799/'
       '1027440201/01.01.01_60/ts_1027440201v010101p0.zip')
ANNEX = Path(__file__).resolve().parent / 'DecBGAN' / 'annex'


def main():
    with urlopen(URL, timeout=25) as response:
        data = response.read(7500000)
    with ZipFile(BytesIO(data)) as bundle:
        for part, suffix in (('C1', '_TCI.TXT'), ('C2', '_CIPM.TXT')):
            name = f'ts_1027440201_Annex{part}_v010101p0'
            matches = [x for x in bundle.namelist() if Path(x).name.lower() == f'{name}.zip'.lower()]
            if not matches:
                raise ValueError(f'{name} is missing in the ETSI archive.')
            target = ANNEX / name
            target.mkdir(parents=True, exist_ok=True)
            with ZipFile(BytesIO(bundle.read(matches[0]))) as annex:
                members = [x for x in annex.namelist() if Path(x).name.upper().endswith(suffix)
                           and Path(x).name.upper().startswith('F80T45X')]
                if not members:
                    raise ValueError(f'No F80T4.5X tables found in {name}.')
                for member in members:
                    (target / Path(member).name).write_bytes(annex.read(member))
            print(f'Installed {len(members)} tables in {target}')


if __name__=='__main__':
    main()
