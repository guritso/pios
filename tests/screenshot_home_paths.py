"""Host consumers agree on the exact, shell-safe paths emitted by both app layouts."""
from pathlib import Path
import sys
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"tools"))
from screenshot_fetch import REMOTE_PATH,SAVED
from vita_web_controller import SAVED as WEB_SAVED

name="shot-0000fe43-120.png"
for root in ("/root/Pictures/Screenshots","/home/1001/Pictures/Screenshots",
             "/home/guritso/Pictures/Screenshots","/sd/pictures/screenshot"):
    path=root+"/"+name
    assert REMOTE_PATH.fullmatch(path)
    line=b"Saved "+path.encode()
    assert SAVED.fullmatch(line)[1]==WEB_SAVED.fullmatch(line)[1]==path.encode()
for root in ("/home/../root/Pictures/Screenshots","/root/../etc/Pictures/Screenshots",
             "/home/user;id/Pictures/Screenshots","/etc","/sd/pictures/other"):
    assert not REMOTE_PATH.fullmatch(root+"/"+name)
for suffix in ("\nnext",";id"," | more",".part","/.."):
    path="/root/Pictures/Screenshots/"+name+suffix
    assert not REMOTE_PATH.fullmatch(path) and not SAVED.fullmatch(("Saved "+path).encode())
print("screenshot paths: canonical and legacy accepted, traversal and shell fragments rejected")
