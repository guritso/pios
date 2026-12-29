from pathlib import Path
import os

peer=os.environ.get('VITA_IP','10.42.77.207')
ssh=['ssh','-T','-oBatchMode=yes','-oConnectTimeout=6','-oStrictHostKeyChecking=yes',
     '-oHostKeyAlias=10.42.77.207','-oIdentitiesOnly=yes','-i',str(Path.home()/'.ssh/id_ed25519_vita'),
     'root@'+peer]
