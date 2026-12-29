# The messages of tests/mic-vectors.h, made with OpenSSL (python cryptography) and nothing of DSWifi, so that both
# do not share a mistake. Only needed to change them: python3 tests/mic-vectors.py > tests/mic-vectors.h
import hashlib,hmac,struct
from cryptography.hazmat.primitives.keywrap import aes_key_wrap
pmk=hashlib.pbkdf2_hmac('sha1',b'password',b'IEEE',4096,32)
assert pmk.hex()=='f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e' # IEEE 802.11i, annex H.4
assert aes_key_wrap(bytes(range(16)),bytes.fromhex('00112233445566778899aabbccddeeff')).hex()=='1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5' # RFC 3394, 4.1
AP=bytes.fromhex('020000000a01'); STA=bytes.fromhex('020000000b02')
def ptk(an,sn,key=pmk):
    d=b'Pairwise key expansion\0'+min(AP,STA)+max(AP,STA)+min(an,sn)+max(an,sn)
    o=b''.join(hmac.new(key,d+bytes([i]),hashlib.sha1).digest() for i in range(4))
    return o[:16],o[16:32],o[32:48]
def msg(info,count,nonce=bytes(32),rsc=bytes(8),data=b'',kck=None,version=1,keylen=0):
    b=bytes([2])+struct.pack('>HHQ',info,keylen,count)+nonce+bytes(16)+rsc+bytes(8)+bytes(16)+struct.pack('>H',len(data))+data
    m=bytes([version,3])+struct.pack('>H',len(b))+b
    if kck: m=m[:81]+hmac.new(kck,m,hashlib.sha1).digest()[:16]+m[97:]
    return m
RSN=bytes.fromhex('30140100000fac040100000fac040100000fac020000')
def wrap(kek,gtk,at,ie=True):
    d=(RSN if ie else b'')+bytes([0xdd,6+len(gtk)])+bytes.fromhex('000fac01')+bytes([at,0])+gtk
    if len(d)%8: d+=b'\xdd'; d+=bytes(-len(d)%8)
    return aes_key_wrap(kek,d)
A1=hashlib.sha256(b'anonce 1').digest(); A2=hashlib.sha256(b'anonce 2').digest(); A3=hashlib.sha256(b'anonce of a stranger').digest()
S=[bytes((0x40*(n+1)+i)&255 for i in range(32)) for n in range(3)] # what the test's Wifi_Random gives
G1=hashlib.md5(b'group 1').digest(); G2=hashlib.md5(b'group 2').digest(); G3=hashlib.md5(b'group 3').digest()
R=bytes([9,1,0,0,0,0,0,0])
c,e,t=ptk(A1,S[0]); c2,e2,t2=ptk(A2,S[1])
bad=ptk(A1,S[0],hashlib.pbkdf2_hmac('sha1',b'not the password',b'IEEE',4096,32))
out={
 'pmk':pmk,'ap':AP,'sta':STA,'tk1':t,'tk2':t2,'g1':G1,'g2':G2,'g3':G3,'rsc':R,
 'm1':msg(0x008A,1,A1,keylen=16),'m1_again':msg(0x008A,2,A1,keylen=16),'m1_stranger':msg(0x008A,9,A3,keylen=16),
 'm3':msg(0x13CA,3,A1,R,wrap(e,G1,1),c,keylen=16),'m3_again':msg(0x13CA,4,A1,R,wrap(e,G1,1),c,keylen=16),
 'm3_v2':msg(0x13CA,3,A1,R,wrap(e,G1,1),c,version=2,keylen=16),
 'm3_first':msg(0x13CA,2,A1,R,wrap(e,G1,1),c,keylen=16),
 'm3_zero':msg(0x13CA,0,A1,R,wrap(e,G1,1),c,keylen=16),
 'm3_other_password':msg(0x13CA,3,A1,R,wrap(bad[1],G1,1),bad[0],keylen=16),
 'm3_stranger':msg(0x13CA,10,A3,bytes(8),bytes(56),bytes(16),keylen=16),
 'group2':msg(0x1382,5,bytes(32),R,wrap(e,G2,2,False),c),'group3':msg(0x1382,6,bytes(32),R,wrap(e,G3,1,False),c),
 'group_nonce':msg(0x1382,5,A1,R,wrap(e,G2,2,False),c,keylen=16),
 'm1_new':msg(0x008A,7,A2,keylen=16),'m3_new':msg(0x13CA,8,A2,R,wrap(e2,G2,2),c2,keylen=16),
 'm1_reset':msg(0x008A,0,A1,keylen=16),'m3_reset':msg(0x13CA,1,A1,R,wrap(e,G1,1),c,keylen=16),
 'big':msg(0x13CA,3,A1,R,aes_key_wrap(e,RSN+bytes([0xdd,22])+bytes.fromhex('000fac010100')+G1+b'\xdd\xc0'+bytes(192)+b'\xdd'+bytes(7)),c,keylen=16),
 # what the console must say
 'say2':msg(0x010A,1,S[0],data=RSN,kck=c),'say2_again':msg(0x010A,2,S[0],data=RSN,kck=c),
 'say4':msg(0x030A,3,kck=c),'say4_again':msg(0x030A,4,kck=c),'say_group2':msg(0x0302,5,kck=c),
}
print('// Made by mic-vectors.py with OpenSSL. PMK: IEEE 802.11i annex H.4; key wrap checked with RFC 3394 4.1.')
for k,v in out.items(): print(f'static const unsigned char {k}[{len(v)}] = {{'+','.join(str(x) for x in v)+'};')