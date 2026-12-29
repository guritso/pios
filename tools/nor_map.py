"""Account for complete erase sectors in two matching offline VITA dumps."""
from argparse import ArgumentParser
from pathlib import Path
from vita_nor import STAGE, NV
from boot_ab import SIZE

REGIONS = (
    (0, SIZE, 'Stock prefix and reset vector'),
    (SIZE, 2*SIZE, 'Slot A'),
    (2*SIZE, 3*SIZE, 'Slot B'),
    (3*SIZE, STAGE, 'Stock DRPS tail and padding'),
    (STAGE, NV, 'Loader reservation'),
    (NV, 4*SIZE, 'Factory and running NV'),
)

def main():
    parser=ArgumentParser(description=__doc__)
    parser.add_argument('first',type=Path)
    parser.add_argument('second',type=Path)
    parser.add_argument('--stock',type=Path,required=True)
    args=parser.parse_args()
    image=args.first.read_bytes()
    stock=args.stock.read_bytes()
    if len(image)!=4*SIZE or len(stock)!=len(image) or image!=args.second.read_bytes():
        parser.error('require two matching full reads and a 4 MiB reference')
    print('Range (end exclusive)   KiB   erased KiB   changed bytes vs reference')
    for lo,hi,label in REGIONS:
        empty=sum(image[i:i+4096]==b'\xff'*4096 for i in range(lo,hi,4096))
        delta=sum(a!=b for a,b in zip(image[lo:hi],stock[lo:hi]))
        print(f'{lo:#08x}..{hi:#08x}  {(hi-lo)//1024:6} {empty*4:12} {delta:12}   {label}')
    print('Erased counts whole 4 KiB sectors. No allocation permission is implied.')

if __name__=='__main__':
    main()
