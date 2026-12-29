"""Physical Arch NAP: disconnect the verified VITA ACL once and validate rejoin."""
import argparse
import re
import subprocess
import time
from combined import check, resolve, remote, run, tcp, dns, icmp, http, peer

def snapshot():
    text=remote("bt cm4")
    fields={key:int(n) for key,n in re.findall(r"(\w+)=(\d+)",text)}
    assert fields["lease"]==1 and fields["fallback"]==0
    assert fields["control"]>=2 and not fields["errors"] and not fields["timeout"]
    return fields

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--disconnect",action="store_true",required=True)
    parser.parse_args()
    old=snapshot()
    row=subprocess.check_output(["ip","neigh","show",peer,"dev","vita-nap"],text=True)
    address=re.search(r"lladdr ([0-9a-f:]{17})",row).group(1).upper()
    connected=subprocess.check_output(["bluetoothctl","devices","Connected"],text=True)
    assert any(line.startswith("Device "+address+" ") for line in connected.splitlines())
    start=time.monotonic()
    subprocess.run(["bluetoothctl","disconnect",address],check=True,timeout=12,stdout=subprocess.DEVNULL)
    while time.monotonic()-start<80:
        if not subprocess.call(["ping","-n","-I","vita-nap","-c","1","-W","1",peer],
                               stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL):
            break
        time.sleep(.25)
    else:
        raise TimeoutError("PAN rejoin")
    print(f"First ping {time.monotonic()-start:.3f}s",flush=True)
    new=snapshot()
    assert new["link"]>old["link"] and new["control"]>=old["control"]+2
    assert new["loss"]==old["loss"]
    print(f"Verified SSH {time.monotonic()-start:.3f}s",flush=True)
    run([(resolve,), (tcp,6), (dns,4), (icmp,4)])
    check("bt tcp 8080","CM4 HTTP 200")
    check("bt udp 53","CM4 UDP DNS OK")
    http()
    snapshot()

if __name__=="__main__":
    main()
