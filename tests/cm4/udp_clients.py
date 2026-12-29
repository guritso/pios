import socket, struct, time
from perf import peer
size = 26

def exercise(nonce, loaded):
    # Two source ports each address both local ports with the same nonce.
    clients = [socket.socket(socket.AF_INET,socket.SOCK_DGRAM) for _ in range(3)]
    for s in clients:
        s.bind(("10.42.77.1",0))
        s.settimeout(2.5)
    retries = 0

    def batch(requests):
        nonlocal retries
        pending = {}
        for i, op, seq, value, decision, total in requests:
            client, port = clients[i%2 if i<4 else 2], 42424+i//2 if i<4 else 42424
            length = size
            tail = bytes((j*13+seq+i)&255 for j in range(length))
            pending[client,port] = (struct.pack("<4I",op,nonce,seq,value)+tail,decision,seq,total)
        for attempt in range(3):
            for (s,port),(packet,_,_,_) in pending.items():
                s.sendto(packet,(peer,port))
                retries += int(attempt != 0)
            while pending:
                s = next(iter(pending))[0]
                try:
                    reply,(ip,port) = s.recvfrom(128)
                except socket.timeout:
                    break
                assert ip == peer
                got = struct.unpack("<4I",reply[:16])
                assert got[1] == nonce
                if (s,port) not in pending or got[2] < pending[s,port][2]:
                    print("late duplicate",nonce,port,got)
                    continue
                request,decision,seq,total = pending.pop((s,port))
                assert reply[16:] == (b"" if nonce >> 31 else request[16:]), (nonce,port,got,reply.hex(),request.hex())
                if attempt and decision == 1 and got[0] == 2:
                    decision = 2
                assert got == (decision,nonce,seq,total), (got,decision,nonce,seq,total)
            if not pending:
                return
        raise TimeoutError(nonce)

    try:
        batch([(i,1,0,0,1,0) for i in range(4)])
        if not loaded:
            batch([(4,1,0,0,0,0)])
        rounds = 10 if loaded else 1
        for j in range(1,rounds+1):
            if loaded:
                time.sleep(0.35)
            batch([(i,2,j,i+1,1,(i+1)*j) for i in range(4)])
        if loaded:
            batch([(i,3,rounds+1,0,1,(i+1)*rounds) for i in range(4)])
        else:
            batch([(0,3,2,0,1,1)])
            batch([(0,3,2,0,2,1)])
            batch([(4,1,0,0,1,0)])
            batch([(0,2,3,1,0,0)])
            batch([(i,2,2,8,1,i+9) for i in (1,2,3)])
            batch([(i,3,3,0,1,i+9) for i in (1,2,3)] + [(4,3,1,0,1,0)])
        print("UDP OK",nonce,"loaded",loaded,"retries",retries,flush=True)
    finally:
        for s in clients:
            s.close()
