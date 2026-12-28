#!/usr/bin/env python3
"""Private, temporary phone keypad for the authenticated PiOS graphical seat."""
import argparse
import json
import re
import secrets
import subprocess
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ORDINARY = frozenset("up down left right ok menu back tab star hash 0 1 2 3 4 5 6 7 8 9".split())
KEYS = ORDINARY | {"red"} | {"fn+"+k for k in ORDINARY}
from screenshot_fetch import SAVED
HTML = r"""<!doctype html>
<html lang="pt-BR"><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1, viewport-fit=cover"><title>Vita • Controle</title>
<style>
:root{color-scheme:dark;font-family:system-ui,sans-serif;background:#10131c;color:#e9eef9}*{box-sizing:border-box}body{margin:0;min-height:100dvh;display:grid;place-items:center;padding:12px}main{width:min(100%,430px);display:grid;gap:14px}header{display:flex;align-items:center;justify-content:space-between}h1{font-size:22px;margin:0}small,#status{color:#a7b3c9}#status{font-size:13px;min-height:1.2em;overflow-wrap:anywhere}.screen{background:#070a10;border:1px solid #313a50;border-radius:14px;display:grid;place-items:center;min-height:105px;overflow:hidden}img{width:min(100%,320px);image-rendering:pixelated;display:block}.screen img[hidden]{display:none}.screen small{padding:16px}button,input,textarea{font:inherit;color:inherit;border:1px solid #3c4960;background:#222a3a;border-radius:11px}button{min-height:49px;touch-action:manipulation;user-select:none;cursor:pointer;font-weight:650}button:active,button.pressed{background:#536fa4;transform:scale(.97)}button:disabled{opacity:.45}button.primary{background:#31527c}button.green{color:#89e8a9}button.red{color:#ff9e9e}button.active{background:#536fa4;border-color:#a5c8ff}input[type=checkbox]{accent-color:#78abf0;width:18px;height:18px;vertical-align:middle}.nav{display:grid;grid-template-columns:repeat(3,1fr);gap:7px}.pad{display:grid;grid-template-columns:repeat(3,1fr);gap:7px}.pad button{font-size:22px;min-height:49px}.pad small{font-size:10px;letter-spacing:1px;margin-left:6px}.row{display:flex;gap:8px;align-items:center}.row>*{flex:1}textarea{width:100%;resize:vertical;min-height:50px;padding:10px}label{font-size:13px;color:#b5c3dc}input[type=number]{width:70px;padding:8px}details{border:1px solid #313a50;border-radius:11px;padding:12px}summary{cursor:pointer}p.note{font-size:12px;color:#a7b3c9;margin:6px 0}footer{font-size:11px;color:#75819a}
</style><main><header><div><h1>Vita</h1><small>Controle físico · PiOS</small></div><button id="capture">📷 Atualizar tela</button></header>
<div class="screen"><small id="placeholder">Pressione “Atualizar tela” para ver o Vita.</small><img id="screen" alt="Tela do Vita" hidden></div>
<div id="status" role="status" aria-live="polite">Pronto.</div>
<div class="row"><button id="wake">Acender tela</button><label><input type="checkbox" id="keep"> Manter acesa ao usar</label></div>
<div class="row"><button id="fn" aria-pressed="false">SOS / Fn</button><button data-key="red" class="red">Vermelho</button></div>
<div class="nav"><button data-key="menu">Menu</button><button data-key="up">↑</button><button data-key="back">Voltar</button><button data-key="left">←</button><button data-key="ok" class="primary">OK</button><button data-key="right">→</button><button data-key="tab" class="green">Verde</button><button data-key="down">↓</button><button id="clear">Limpar fila</button></div>
<div class="pad"><button data-key="1">1<small> . −</small></button><button data-key="2">2<small>ABC</small></button><button data-key="3">3<small>DEF</small></button><button data-key="4">4<small>GHI</small></button><button data-key="5">5<small>JKL</small></button><button data-key="6">6<small>MNO</small></button><button data-key="7">7<small>PQRS</small></button><button data-key="8">8<small>TUV</small></button><button data-key="9">9<small>WXYZ</small></button><button data-key="star">*</button><button data-key="0">0</button><button data-key="hash">#</button></div>
<details><summary>Texto e sequência</summary><p class="note">Texto para apps que aceitam entrada, como Terminal e Nano.</p><textarea id="text" placeholder="Digite aqui" rows="2" maxlength="4096"></textarea><div class="row"><button id="paste">Enviar texto</button><button id="type">Digitar</button></div><p class="note">Sequência (ex.: up up ok down)</p><textarea id="sequence" rows="2" placeholder="right right ok" maxlength="800"></textarea><div class="row"><label>Delay (ms) <input type="number" id="delay" value="150" min="0" max="2000"></label><button id="sendseq">Executar</button></div></details>
<footer>Conexão privada. Só controla o app visível. SOS: toque e depois escolha uma tecla. Vermelho é toque curto. As funções de sistema e tela exigem kernel novo + keytap 1.3.0. O bloqueio físico continua tendo prioridade.</footer></main>
<script>
const st=document.querySelector('#status'), queue=[]; let running=false,timer=0,fn=false;
const keep=document.querySelector("#keep");
keep.checked=localStorage.getItem("vita-keep-awake")==="1";keep.onchange=()=>localStorage.setItem("vita-keep-awake",keep.checked?"1":"0");
const fnButton=document.querySelector("#fn");function setFn(v){fn=v;fnButton.classList.toggle("active",v);fnButton.setAttribute("aria-pressed",String(v));}fnButton.onclick=()=>setFn(!fn);
function status(s){st.textContent=s}
async function api(obj){let r=await fetch('api',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(obj)});if(!r.ok){let e=await r.json();throw Error(e.error||r.status)}return r}
async function pump(){if(running||!queue.length)return; running=true;let keys=queue.splice(0,24); status('Enviando '+keys.join(' · '));try{await api({op:'keys',keys,delay:150,wake:keep.checked});status('Teclas entregues.')}catch(e){status(e.message);queue.length=0}finally{running=false;if(queue.length)pump()}}
document.querySelectorAll('[data-key]').forEach(b=>b.onclick=()=>{const k=b.dataset.key;queue.push(fn && k!=="red"?"fn+"+k:k);setFn(false);status('Na fila: '+queue.length);clearTimeout(timer);timer=setTimeout(pump,90)});
document.querySelector('#clear').onclick=()=>{queue.length=0;status(running?'Fila limpa; comando atual termina.':'Fila limpa.')};
async function job(obj){if(running||queue.length){status('Aguarde a fila de teclas.');return}running=true;status('Executando…');try{let r=await api({...obj,wake:keep.checked});if(obj.op==='capture'){let img=document.querySelector('#screen'); if(img.src.startsWith('blob:'))URL.revokeObjectURL(img.src);img.src=URL.createObjectURL(await r.blob());img.hidden=false;document.querySelector('#placeholder').hidden=true;}status('Concluído.')}catch(e){status(e.message)}finally{running=false;pump()}}
document.querySelector('#capture').onclick=()=>job({op:'capture'});
document.querySelector('#wake').onclick=()=>job({op:'wake'});
for(let op of ['paste','type'])document.querySelector('#'+op).onclick=()=>job({op:'text',text:document.querySelector('#text').value,paced:op==='type'});
document.querySelector('#sendseq').onclick=()=>job({op:'keys',keys:document.querySelector('#sequence').value.trim().split(/\s+/),delay:Number(document.querySelector('#delay').value)});
</script></html>"""

def main():
    p=argparse.ArgumentParser()
    p.add_argument("--bind",required=True)
    p.add_argument("--port",type=int,default=0)
    p.add_argument("--host",default="10.42.77.207")
    p.add_argument("--hours",type=float,default=4)
    p.add_argument("--token-file",type=Path)
    a=p.parse_args()
    if a.bind not in subprocess.check_output(["tailscale","ip","-4"],text=True).splitlines():
        p.error("Bind to your Tailscale IPv4 address only")
    if a.token_file:
        token=a.token_file.read_text().strip()
        if not re.fullmatch(r"[A-Za-z0-9_-]{43}",token): p.error("Invalid private token")
    else:
        token=secrets.token_urlsafe(32)
    prefix="/"+token+"/"
    expiry=time.monotonic()+a.hours*3600
    lock=threading.Lock()
    opt=["-oBatchMode=yes","-oIdentitiesOnly=yes","-oStrictHostKeyChecking=yes",f"-oHostKeyAlias={a.host}","-oConnectTimeout=5","-oLogLevel=ERROR","-i",str(Path.home()/".ssh/id_ed25519_vita")]
    target="root@"+a.host
    def ssh(command,data=None,timeout=30):
        r=subprocess.run(["ssh","-T",*opt,target,command],input=data if data is not None else b"",capture_output=True,timeout=timeout)
        if r.returncode:
            raise RuntimeError((r.stdout+r.stderr).decode(errors="replace").strip()[:240] or "SSH recusou o comando")
        return r.stdout
    def execute(obj):
        op=obj.get("op")
        wake=" --wake" if obj.get("wake") is True else ""
        if op=="wake": ssh("keytap --wake"); return None
        if op=="keys":
            keys=obj.get("keys"); delay=obj.get("delay",150)
            if not isinstance(keys,list) or not 1<=len(keys)<=80 or any(not isinstance(k,str) or k not in KEYS for k in keys) or type(delay)!=int or not 0<=delay<=2000:
                raise ValueError("Sequência ou delay inválido.")
            # Stay below the resident shell's length ceiling. All tokens are allowlisted.
            start=time.monotonic()
            for i in range(0,len(keys),24):
                ssh('keytap'+wake+' seq --delay '+str(delay)+' "'+' '.join(keys[i:i+24])+'"',timeout=20+24*delay/1000)
                if time.monotonic()-start>180: raise RuntimeError("Sequência interrompida pelo tempo de sessão")
            return None
        if op=="text":
            t=obj.get("text")
            if not isinstance(t,str) or not 1<=len(t)<=4096 or any(not 32<=ord(c)<=126 for c in t): raise ValueError("Use texto ASCII; Enter é o botão OK.")
            ssh("keytap"+wake+" "+("type" if obj.get("paced") is True else "text")+" --stdin",t.encode(),timeout=30+len(t)*.04)
            return None
        if op=="capture":
            if wake: ssh("keytap --wake")
            out=ssh("screenshot")
            m=next((m for line in out.splitlines() if (m:=SAVED.fullmatch(line))),None)
            if not m: raise RuntimeError("O screenshot não retornou um arquivo válido.")
            captured=m[1].decode('ascii')
            with tempfile.TemporaryDirectory() as d:
                dest=Path(d)/"shot.png"
                ret=subprocess.run(["sftp","-b","-",*opt,target],input=f"get {captured} {dest}\n".encode(),capture_output=True,timeout=30)
                if ret.returncode: raise RuntimeError("Falha ao baixar a captura via SFTP.")
                b=dest.read_bytes()
                if not b.startswith(b"\x89PNG\r\n\x1a\n") or len(b)>256000: raise RuntimeError("Captura inválida.")
                return b
        raise ValueError("Operação inválida.")
    class Handler(BaseHTTPRequestHandler):
        def log_message(self,*_): pass
        def respond(self,code,b,kind="application/json"):
            self.send_response(code); self.send_header("Content-Type",kind); self.send_header("Cache-Control","no-store")
            self.send_header("Referrer-Policy","no-referrer");self.send_header("X-Content-Type-Options","nosniff")
            self.send_header("Content-Security-Policy","default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; img-src blob:; connect-src 'self'; frame-ancestors 'none'")
            self.send_header("Content-Length",str(len(b)));self.end_headers();self.wfile.write(b)
        def error(self,code,s): self.respond(code,json.dumps({"error":s}).encode())
        def valid(self,path):
            return time.monotonic()<expiry and secrets.compare_digest(self.path,path) and self.headers.get("Host")==f"{a.bind}:{server.server_port}"
        def do_GET(self):
            if not self.valid(prefix): return self.error(404,"Controle indisponível.")
            self.respond(200,HTML.encode(),"text/html; charset=utf-8")
        def do_POST(self):
            if not self.valid(prefix+"api") or self.headers.get("Origin")!=f"http://{a.bind}:{server.server_port}": return self.error(403,"Acesso negado.")
            try:
                n=int(self.headers.get("Content-Length","0"))
                if not 0<n<=16000 or self.headers.get_content_type()!="application/json": raise ValueError("Requisição inválida.")
                obj=json.loads(self.rfile.read(n))
                if not isinstance(obj,dict): raise ValueError("Requisição inválida.")
                if not lock.acquire(blocking=False): return self.error(409,"Outro comando está em execução.")
                try: result=execute(obj)
                finally: lock.release()
                if result is None: self.respond(200,b'{"ok":true}')
                else: self.respond(200,result,"image/png")
            except (ValueError,TypeError) as e: self.error(400,str(e))
            except (RuntimeError,subprocess.TimeoutExpired,OSError) as e: self.error(502,str(e)[:240])
    server=ThreadingHTTPServer((a.bind,a.port),Handler)
    server.daemon_threads=True
    timer=threading.Timer(a.hours*3600,server.shutdown);timer.daemon=True;timer.start()
    print(f"http://{a.bind}:{server.server_port}{prefix}",flush=True)
    try:server.serve_forever()
    finally:server.server_close();timer.cancel()
if __name__=="__main__":main()
