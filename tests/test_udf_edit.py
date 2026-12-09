"""Real native UDF Type-1 edit flow against independent disc_inspect extraction.

No UDF tools, external filesystem utilities or OS mounts are needed.
The synthetic metadata builder is independent of the C++ editor.
"""
from __future__ import annotations
import pathlib
import struct
import subprocess
import sys
import tempfile
from test_images import udf_image, B

PARTITION = 300

def p16(data, at, value):
    struct.pack_into('<H', data, at, value)

def p32(data, at, value):
    struct.pack_into('<I', data, at, value)

def p64(data, at, value):
    struct.pack_into('<Q', data, at, value)

def checksum(data, at):
    data[at + 4] = sum(data[at+i] for i in range(16) if i != 4) & 255

def fid(lba, name, directory=False):
    label = b'\x08' + name.encode('ascii')
    size = (38 + len(label) + 3) & ~3
    data = bytearray(size)
    p16(data, 0, 257)
    p16(data, 2, 2)
    data[18] = 2 if directory else 0
    data[19] = len(label)
    p32(data, 20, B)
    p32(data, 24, lba-PARTITION)
    p16(data, 28, 0)
    data[38:38+len(label)] = label
    checksum(data, 0)
    return data

def fe(image, lba, data, directory=False, efe=False):
    start = lba*B
    info = bytearray(B)
    kind = 266 if efe else 261
    base = 216 if efe else 176
    p16(info, 0, kind)
    p16(info, 2, 2)
    info[27] = 4 if directory else 5
    p16(info, 34, 3)
    p64(info, 56, len(data))
    p32(info, 212 if efe else 172, len(data))
    info[base:base+len(data)] = data
    checksum(info, 0)
    image[start:start+B] = info

def base_image(*, layout='embedded', nested=False, efe=False, overlap=False):
    image = bytearray(udf_image())
    image[19*B+1:19*B+6] = b'NSR02'
    # Independent reader tolerated a synthetic FID tagVersion=0; the
    # writer intentionally requires legal ECMA-167 tagVersion 2/3.
    p16(image,301*B+176+2,2)
    checksum(image,301*B+176)
    if layout == 'short':
        # The shortAD records five bytes but occupies the entire 2048-byte
        # sector, so bounded growth can update the shortAD to 100 bytes.
        file = 302*B
        p16(image, file+34, 0)
        p32(image, file+172, 8)
        p32(image, file+176, 5)
        p32(image, file+180, 1 if overlap else 3)
        checksum(image, file)
        image[303*B:303*B+5] = b'world'
    elif efe:
        fe(image,302,b'world',efe=True)
    if nested:
        root = fid(302,'hello') + fid(304,'docs',directory=True)
        fe(image,301,root,directory=True)
        fe(image,304,fid(305,'inner'),directory=True)
        fe(image,305,b'NESTED',efe=efe)
    return image

def fsd_two_sector_image(*, tail='zero'):
    """A valid FSD sequence occupying two logical 2048-byte blocks.

    Relocate the FSD to a free partition extent: the original sector 301
    contains the ROOT FE and MUST NOT be treated as FSD padding.
    """
    image = bytearray(base_image())
    old = 300*B
    new = 340*B  # logical sector 40 of partition 300
    image[new:new+B] = image[old:old+B]
    image[old:old+B] = bytes(B)
    p32(image, new+12, 40)
    checksum(image, new)
    lvd = 261*B
    p32(image, lvd+248, 2*B)
    p32(image, lvd+252, 40)
    checksum(image, lvd)
    if tail == 'terminator':
        second = bytearray(B)
        p16(second, 0, 8)
        p16(second, 2, 2)
        p32(second, 12, 41)
        checksum(second, 0)
        image[new+B:new+2*B] = second
    elif tail == 'duplicate-fsd':
        image[new+B:new+2*B] = image[new:new+B]
    elif tail == 'garbage':
        image[new+B] = 0xff
    elif tail != 'zero':
        raise ValueError(tail)
    return image


def run(exe,*args,success=True):
    proc=subprocess.run([str(exe),*map(str,args)],
                        capture_output=True,timeout=45)
    assert (proc.returncode==0)==success,(
        proc.returncode,proc.stdout.decode(errors='replace'),
        proc.stderr.decode(errors='replace'),args)
    return proc

def check_disc(exe,image,folder):
    run(exe,image,'--extract',folder)


def vat_append_image(*, capacity=300, external_table=False):
    """Independent UDF 2.01 open sequential fixture with capacity beyond EOF."""
    import binascii
    from test_images import udf_vat_image
    raw=udf_vat_image()[:550*B]
    def seal(buf, pos, size, logical):
        p16(buf,pos+2,2)
        p32(buf,pos+12,logical)
        p16(buf,pos+10,size-16)
        p16(buf,pos+8,binascii.crc_hqx(buf[pos+16:pos+size],0))
        checksum(buf,pos)
    def embedded(logical, typ, payload):
        b=bytearray(B)
        p16(b,0,261);p16(b,20,4);p16(b,24,1)
        b[27]=typ;p16(b,34,3);p16(b,48,1)
        p64(b,56,len(payload));p32(b,172,len(payload))
        b[176:176+len(payload)]=payload
        seal(b,0,176+len(payload),logical)
        return b
    volume=bytearray(128)
    volume[:7]=b'\x08VATVOL';volume[-1]=7
    pd=260*B;lvd=261*B
    raw[pd+25:pd+31]=b'+NSR03'
    p32(raw,pd+184,2);p32(raw,pd+192,capacity)
    raw[lvd+84:lvd+212]=volume
    raw[lvd+217:lvd+236]=b'*OSTA UDF Compliant'
    p16(raw,lvd+240,0x0201);p16(raw,lvd+442,1)
    p32(raw,lvd+432,2*B);p32(raw,lvd+436,270)
    seal(raw,pd,512,260);seal(raw,lvd,510,261)
    seal(raw,262*B,512,262)
    for i in range(3):
        at=(264+i)*B
        raw[at:at+B]=raw[(260+i)*B:(261+i)*B]
        seal(raw,at,510 if i==1 else 512,264+i)
    anchor=256*B
    p32(raw,anchor+16,3*B);p32(raw,anchor+24,3*B);p32(raw,anchor+28,264)
    seal(raw,anchor,512,256)
    lvid=270*B
    p16(raw,lvid,9);p32(raw,lvid+28,0);p32(raw,lvid+72,2)
    p32(raw,lvid+80,0xffffffff);p32(raw,lvid+84,0xffffffff)
    p32(raw,lvid+88,capacity);p32(raw,lvid+92,0xffffffff)
    seal(raw,lvid,96,270)
    p16(raw,271*B,8);seal(raw,271*B,512,271)
    fsd=300*B
    p32(raw,fsd+400,B);p16(raw,fsd+408,1)
    seal(raw,fsd,512,0)
    parent=bytearray(40)
    p16(parent,0,257);p16(parent,16,1);parent[18]=10
    p32(parent,20,B);p32(parent,24,1);p16(parent,28,1)
    seal(parent,0,len(parent),1)
    directory=parent
    for number,label in ((2,'hello'),(3,'keep')):
        record=fid(PARTITION+number,label)
        p16(record,16,1);p16(record,28,1)
        p32(record,32,14+number)
        seal(record,0,len(record),1)
        directory+=record
    raw[301*B:302*B]=embedded(1,4,directory)
    raw[302*B:303*B]=embedded(2,5,b'world')
    raw[303*B:304*B]=embedded(3,5,b'keep me')
    for logical in (2,3):
        at=(PARTITION+logical)*B
        p64(raw,at+160,14+logical)
        length=struct.unpack_from('<I',raw,at+172)[0]
        seal(raw,at,176+length,logical)
    vat=bytearray(152+4*(600 if external_table else 4))
    p16(vat,0,152);vat[4:132]=volume
    p32(vat,132,0xffffffff);p32(vat,136,2);p32(vat,140,1)
    for at in (144,146,148):p16(vat,at,0x0201)
    for i in range(4):p32(vat,152+4*i,i)
    if external_table:
        for i in range(4,600):p32(vat,152+4*i,0xffffffff)
        # Physical short_ad VAT file, two recorded sectors.
        raw[547*B:549*B]=vat.ljust(2*B,b'\0')
        entry=embedded(249,248,b'')
        p16(entry,34,0);p64(entry,56,len(vat));p64(entry,64,2)
        p32(entry,172,8);p32(entry,176,len(vat));p32(entry,180,247)
        p64(entry,160,18)
        seal(entry,0,184,249)
        raw[549*B:550*B]=entry
    else:
        raw[549*B:550*B]=embedded(249,248,vat)
        p64(raw,549*B+160,18)
        seal(raw,549*B,176+len(vat),249)
    return raw


def test_vat_append(editor,inspector,root,image,replacement):
    raw=vat_append_image()
    image.write_bytes(raw)
    original=root/'vat-before'
    check_disc(inspector,image,original)
    assert (original/'hello').read_bytes()==b'world'
    assert (original/'keep').read_bytes()==b'keep me'
    for i,body in enumerate((b'new VAT data',b'',b'Z'*(B-176))):
        before=image.read_bytes()
        replacement.write_bytes(body)
        run(editor,image,'add','hello',replacement)
        after=image.read_bytes()
        assert after[:len(before)]==before
        assert len(after)==len(before)+2*B
        old_vat=len(before)//B-PARTITION-1
        assert struct.unpack_from('<I',after,len(after)-B+12)[0]==old_vat+2
        assert struct.unpack_from('<I',after,len(after)-B+176+132)[0]==old_vat
        assert struct.unpack_from('<I',after,len(after)-B+176+152+8)[0]==old_vat+1
        assert struct.unpack_from('<I',after,len(after)-2*B+12)[0]==2
        out=root/f'vat-append-{i}'
        check_disc(inspector,image,out)
        assert (out/'hello').read_bytes()==body
        assert (out/'keep').read_bytes()==b'keep me'
    committed=image.read_bytes()
    replacement.write_bytes(b'cancelled')
    run(editor,image,'cancel','hello',replacement,success=False)
    assert image.read_bytes()==committed
    for args in (('add','HELLO',replacement),('delete','missing'),('mkdir','missing/DIR')):
        run(editor,image,*args,success=False)
        assert image.read_bytes()==committed
    replacement.write_bytes(b'X'*(60*B))
    run(editor,image,'add','hello',replacement,success=False)
    assert image.read_bytes()==committed
    replacement.write_bytes(b'valid size')
    damaged=bytearray(committed)
    damaged[-B+4]^=1
    image.write_bytes(damaged)
    run(editor,image,'add','hello',replacement,success=False)
    assert image.read_bytes()==damaged
    # Historical VAT remains readable but may not be used for a write.
    alias=bytearray(raw)
    p32(alias,549*B+176+152+12,2)
    import binascii
    p16(alias,549*B+8,binascii.crc_hqx(alias[549*B+16:549*B+344],0))
    checksum(alias,549*B)
    image.write_bytes(alias)
    run(editor,image,'add','hello',replacement,success=False)
    assert image.read_bytes()==alias
    assert not list(root.glob('.iso-wcx-edit-*'))

def test_vat_external(editor,inspector,root,image,replacement):
    for external_table in (False,True):
        image.write_bytes(vat_append_image(capacity=4096,external_table=external_table))
        initial=image.read_bytes()
        # First exercise inline-to-external, then external-to-external,
        # followed by shrink to embedded data. Each old session remains.
        for i,body in enumerate((b'FIRST'*180003,b'NEXT'*300007,b'SMALL')):
            before=image.read_bytes()
            replacement.write_bytes(body)
            run(editor,image,'add','hello',replacement)
            after=image.read_bytes()
            payload_blocks=(len(body)+B-1)//B if len(body)>B-176 else 0
            vat_blocks=2 if external_table else 0
            assert after[:len(before)]==before
            assert len(after)==len(before)+(payload_blocks+vat_blocks+2)*B
            old_vat=len(before)//B-PARTITION-1
            new_fe=len(before)+payload_blocks*B
            assert struct.unpack_from('<I',after,new_fe+12)[0]==2
            assert struct.unpack_from('<Q',after,new_fe+56)[0]==len(body)
            if payload_blocks:
                assert struct.unpack_from('<H',after,new_fe+34)[0]==1
                assert struct.unpack_from('<Q',after,new_fe+64)[0]==payload_blocks
                assert struct.unpack_from('<IIH',after,new_fe+176)==(len(body),old_vat+1,0)
                assert after[len(before):len(before)+len(body)]==body
                assert not any(after[len(before)+len(body):new_fe])
            else:
                assert struct.unpack_from('<H',after,new_fe+34)[0]==3
            vat_fe=len(after)-B
            assert struct.unpack_from('<I',after,vat_fe+12)[0]==len(after)//B-PARTITION-1
            if external_table:
                assert struct.unpack_from('<H',after,vat_fe+34)[0]==0
                length,logical=struct.unpack_from('<II',after,vat_fe+176)
                assert length==2552 and logical==new_fe//B-PARTITION+1
                vat_at=(PARTITION+logical)*B
            else:
                vat_at=vat_fe+176
            assert struct.unpack_from('<I',after,vat_at+132)[0]==old_vat
            assert struct.unpack_from('<I',after,vat_at+152+8)[0]==new_fe//B-PARTITION
            if external_table:
                assert struct.unpack_from('<I',after,vat_at+152+599*4)[0]==0xffffffff
            out=root/f'vat-physical-{external_table}-{i}'
            check_disc(inspector,image,out)
            assert (out/'hello').read_bytes()==body
            assert (out/'keep').read_bytes()==b'keep me'
        committed=image.read_bytes()
        replacement.write_bytes(b'CANCEL'*300000)
        run(editor,image,'cancel','hello',replacement,success=False)
        assert image.read_bytes()==committed
        assert committed[:len(initial)]==initial
        # Refuse a table/data alias: physical data cannot refer to a
        # virtual FE block, even if the public reader can read its bytes.
        bad=bytearray(initial)
        fe_at=302*B
        p16(bad,fe_at+34,1);p64(bad,fe_at+56,B);p64(bad,fe_at+64,1)
        p32(bad,fe_at+172,16);p32(bad,fe_at+176,B)
        p32(bad,fe_at+180,3);p16(bad,fe_at+184,0)
        bad[fe_at+186:fe_at+192]=bytes(6)
        import binascii
        p16(bad,fe_at+10,176)
        p16(bad,fe_at+8,binascii.crc_hqx(bad[fe_at+16:fe_at+192],0))
        checksum(bad,fe_at)
        image.write_bytes(bad)
        run(editor,image,'add','hello',replacement,success=False)
        assert image.read_bytes()==bad
        assert not list(root.glob('.iso-wcx-edit-*'))


def test_vat_root_mutations(editor,inspector,root,image,replacement):
    # Independent raw VAT/FE/FID assertions as well as Disc extraction.
    # Force the small VAT to become external on first creation.
    import binascii
    for external in (False,True):
        raw=vat_append_image(capacity=8192,external_table=external)
        if not external:
            at=549*B
            vat=bytearray(raw[at+176:at+176+168])
            vat.extend(b'\xff'*(B-176-len(vat)))
            raw[at+176:at+B]=vat
            p64(raw,at+56,len(vat));p32(raw,at+172,len(vat))
            p16(raw,at+10,B-16)
            p16(raw,at+8,binascii.crc_hqx(raw[at+16:at+B],0))
            checksum(raw,at)
        image.write_bytes(raw)
        def table(data):
            fe=len(data)-B
            mode=struct.unpack_from('<H',data,fe+34)[0]
            size=struct.unpack_from('<Q',data,fe+56)[0]
            if mode==3:
                vat=data[fe+176:fe+176+size]
            else:
                length,lba=struct.unpack_from('<II',data,fe+176)
                assert mode==0 and size==length
                vat=data[(PARTITION+lba)*B:(PARTITION+lba)*B+length]
            header=struct.unpack_from('<H',vat,0)[0]
            mapping=list(struct.unpack_from('<'+'I'*((len(vat)-header)//4),vat,header))
            return vat,mapping,struct.unpack_from('<Q',data,fe+160)[0]
        def root_fids(data,mapping):
            at=(PARTITION+mapping[1])*B
            end=at+176+struct.unpack_from('<I',data,at+172)[0]
            pos=at+176
            names={}
            while pos<end:
                n=data[pos+19]
                size=(38+n+3)&~3
                assert struct.unpack_from('<I',data,pos+12)[0]==1
                assert struct.unpack_from('<H',data,pos+8)[0]==binascii.crc_hqx(data[pos+16:pos+size],0)
                if n:
                    name=data[pos+39:pos+38+n].decode('ascii')
                    names[name]=(struct.unpack_from('<I',data,pos+24)[0],
                                 struct.unpack_from('<I',data,pos+32)[0])
                pos+=size
            assert pos==end
            return names
        expected={'hello':b'world','keep':b'keep me'}
        retired=set()
        for i,(action,name,body) in enumerate((
            ('add','NEW.TXT',b'new'),
            ('add','BULK.BIN',b'physical data'*1000),
            ('delete','hello',None),
            ('delete','NEW.TXT',None),
            ('add','NEW.TXT',b'recreated'),
            ('delete','BULK.BIN',None),
            ('delete','keep',None))):
            before=image.read_bytes()
            old_table,old_mapping,old_uid=table(before)
            old_fids=root_fids(before,old_mapping)
            if action=='add':
                replacement.write_bytes(body)
                run(editor,image,'add',name,replacement)
                expected[name]=body
            else:
                run(editor,image,'delete',name)
                del expected[name]
                retired.add(old_fids[name][0])
            after=image.read_bytes()
            vat,mapping,uid=table(after)
            assert after[:len(before)]==before
            assert struct.unpack_from('<I',vat,132)[0]==len(before)//B-PARTITION-1
            assert struct.unpack_from('<II',vat,136)==(len(expected),1)
            assert uid>old_uid
            assert mapping[1]!=old_mapping[1]
            fids=root_fids(after,mapping)
            assert set(fids)==set(expected)
            for key,value in old_fids.items():
                if key in expected and key!=name:assert fids[key]==value
            assert all(mapping[lba]==0xffffffff for lba in retired)
            if action=='add':
                lba,unique=fids[name]
                assert lba==len(old_mapping) and len(mapping)==lba+1
                assert unique==old_uid+1 and uid==unique+1
                fe=(PARTITION+mapping[lba])*B
                assert struct.unpack_from('<I',after,fe+12)[0]==lba
                assert struct.unpack_from('<Q',after,fe+160)[0]==unique
            else:
                assert len(mapping)==len(old_mapping)
            out=root/f'vat-root-{external}-{i}'
            check_disc(inspector,image,out)
            assert {p.name:p.read_bytes() for p in out.iterdir()}==expected
        committed=image.read_bytes()
        run(editor,image,'delete','DOES-NOT-EXIST',success=False)
        assert image.read_bytes()==committed
        replacement.write_bytes(b'cancel')
        run(editor,image,'cancel','ABORT.TXT',replacement,success=False)
        assert image.read_bytes()==committed
        assert not list(root.glob('.iso-wcx-edit-*'))


def test_vat_nested(editor,inspector,root,image,replacement):
    import binascii
    for external in (False,True):
        image.write_bytes(vat_append_image(capacity=8192,external_table=external))
        original=image.read_bytes()
        expected={'hello':b'world','keep':b'keep me'}
        directories={''}
        retired=set()
        def read_tree(data):
            at=len(data)-B
            length=struct.unpack_from('<Q',data,at+56)[0]
            if struct.unpack_from('<H',data,at+34)[0]==3:
                table=data[at+176:at+176+length]
            else:
                size,lba=struct.unpack_from('<II',data,at+176)
                assert size==length
                table=data[(PARTITION+lba)*B:(PARTITION+lba)*B+size]
            header=struct.unpack_from('<H',table,0)[0]
            mapping=struct.unpack_from('<'+'I'*((len(table)-header)//4),table,header)
            found={}
            def sector(logical):
                start=(PARTITION+mapping[logical])*B
                return data[start:start+B]
            def walk(logical,parent,parent_uid,path):
                fe=sector(logical)
                uid=struct.unpack_from('<Q',fe,160)[0]
                assert struct.unpack_from('<I',fe,12)[0]==logical and fe[27]==4
                end=176+struct.unpack_from('<I',fe,172)[0]
                pos=176
                subdirs=0
                while pos<end:
                    n=fe[pos+19]
                    fid_bytes=(38+n+3)&~3
                    assert struct.unpack_from('<I',fe,pos+12)[0]==logical
                    assert struct.unpack_from('<H',fe,pos+8)[0]==binascii.crc_hqx(fe[pos+16:pos+fid_bytes],0)
                    child=struct.unpack_from('<I',fe,pos+24)[0]
                    fid_uid=struct.unpack_from('<I',fe,pos+32)[0]
                    flags=fe[pos+18]
                    if pos==176:
                        assert flags==10 and n==0 and child==parent and fid_uid==parent_uid
                    else:
                        assert flags in (0,2) and n
                        name=fe[pos+39:pos+38+n].decode('ascii')
                        key=path+'/'+name if path else name
                        child_fe=sector(child)
                        assert struct.unpack_from('<I',child_fe,12)[0]==child
                        assert struct.unpack_from('<Q',child_fe,160)[0]==fid_uid
                        found[key]=(child,fid_uid,flags==2)
                        if flags==2:
                            subdirs+=1
                            walk(child,logical,uid,key)
                    pos+=fid_bytes
                assert pos==end
                assert struct.unpack_from('<H',fe,48)[0]==1+subdirs
            walk(1,1,0,'')
            assert struct.unpack_from('<II',table,136)==(
                sum(not obj[2] for obj in found.values()),
                1+sum(obj[2] for obj in found.values()))
            return found,mapping,table
        for i,(action,name,body) in enumerate((
            ('mkdir','A',None),
            ('mkdir','A/B',None),
            ('add','A/B/NEW.TXT',b'first'),
            ('add','A/B/NEW.TXT',b'longer data'*1000),
            ('add','A/KEEP.BIN',b'separate'),
            ('mkdir','OTHER',None),
            ('delete','A/B/NEW.TXT',None),
            ('delete','A/B',None),
            ('delete','A/KEEP.BIN',None),
            ('delete','A',None),
            ('mkdir','A',None),
            ('delete','A',None),
            ('delete','OTHER',None))):
            before=image.read_bytes()
            old,old_map,_=read_tree(before)
            if action=='mkdir':
                run(editor,image,'mkdir',name)
                directories.add(name)
            elif action=='add':
                replacement.write_bytes(body)
                run(editor,image,'add',name,replacement)
                expected[name]=body
            else:
                run(editor,image,'delete',name)
                if name in directories:directories.remove(name)
                else:del expected[name]
                retired.add(old[name][0])
            after=image.read_bytes()
            assert after[:len(before)]==before
            found,mapping,vat=read_tree(after)
            assert struct.unpack_from('<I',vat,132)[0]==len(before)//B-PARTITION-1
            assert set(found)==set(expected)|(directories-{''})
            assert all(mapping[lba]==0xffffffff for lba in retired)
            for key,entry in old.items():
                if key in found:assert found[key]==entry
            if name not in old and name in found:
                assert found[name][0]==len(old_map)
            out=root/f'vat-nested-{external}-{i}'
            check_disc(inspector,image,out)
            assert {p.relative_to(out).as_posix() for p in out.rglob('*') if p.is_dir()}==directories-{''}
            assert {p.relative_to(out).as_posix():p.read_bytes() for p in out.rglob('*') if p.is_file()}==expected
            if i==2:
                # No conflicting removal/addition, overwrite or orphan.
                for args in (('batch','delete','A','add','A/B/NEWER.TXT',replacement),
                             ('batch','delete','A/B','delete','A/B/missing'),
                             ('mkdir','A/B'),('mkdir','missing/child'),
                             ('add','A/B',replacement),
                             ('add','A/B/new.txt',replacement)):
                    run(editor,image,*args,success=False)
                    assert image.read_bytes()==after
                run(editor,image,'cancel','A/B/CANCEL.BIN',replacement,success=False)
                assert image.read_bytes()==after
        assert image.read_bytes()[:len(original)]==original
        assert not list(root.glob('.iso-wcx-edit-*'))


def test_vat_batch(editor,inspector,root,image,replacement):
    # A single append transaction can mix changes, submit children before
    # their mkdir, and remove several FIDs from the same original parent.
    import binascii
    small=root/'vat-batch-small.txt'
    big=root/'vat-batch-large.bin'
    small.write_bytes(b'NEW')
    big.write_bytes(b'large payload'*7000)
    def snapshot(data):
        fe=len(data)-B
        length=struct.unpack_from('<Q',data,fe+56)[0]
        if struct.unpack_from('<H',data,fe+34)[0]==3:
            vat=data[fe+176:fe+176+length]
        else:
            size,lba=struct.unpack_from('<II',data,fe+176)
            assert size==length
            vat=data[(PARTITION+lba)*B:(PARTITION+lba)*B+length]
        header=struct.unpack_from('<H',vat,0)[0]
        mapping=struct.unpack_from('<'+'I'*((length-header)//4),vat,header)
        return vat,mapping
    for external in (False,True):
        original=vat_append_image(capacity=8192,external_table=external)
        image.write_bytes(original)
        original_vat,original_map=snapshot(original)
        run(editor,image,'batch',
            'add','A/B/LARGE.BIN',big,
            'add','A/SMALL.TXT',small,
            'mkdir','A/B','mkdir','A',
            'delete','hello','add','keep',big,
            'add','ROOT.TXT',small)
        grown=image.read_bytes()
        vat,mapping=snapshot(grown)
        assert grown[:len(original)]==original
        # One final VAT ICB points directly at the old transaction.
        assert struct.unpack_from('<I',vat,132)[0]==len(original)//B-PARTITION-1
        assert struct.unpack_from('<II',vat,136)==(4,3)
        assert mapping[2]==0xffffffff
        assert len(mapping)==len(original_map)+5
        blocks=(big.stat().st_size+B-1)//B
        # Four changed regular FEs, three dirty directory FEs, two
        # payloads, one VAT ICB and optional external table.
        assert len(grown)-len(original)==(2*blocks+4+3+1+(2 if external else 0))*B
        out=root/f'vat-batch-{external}-one'
        check_disc(inspector,image,out)
        assert {p.relative_to(out).as_posix():p.read_bytes() for p in out.rglob('*') if p.is_file()}=={
            'A/B/LARGE.BIN':big.read_bytes(),'A/SMALL.TXT':small.read_bytes(),
            'keep':big.read_bytes(),'ROOT.TXT':small.read_bytes()}
        assert {p.relative_to(out).as_posix() for p in out.rglob('*') if p.is_dir()}=={'A','A/B'}
        # Explicit child deletion may be submitted after its parent.
        run(editor,image,'batch','delete','A','delete','A/B',
            'delete','A/SMALL.TXT','delete','A/B/LARGE.BIN',
            'add','keep',small,'delete','ROOT.TXT')
        removed=image.read_bytes()
        new_vat,new_map=snapshot(removed)
        assert removed[:len(grown)]==grown
        assert struct.unpack_from('<I',new_vat,132)[0]==len(grown)//B-PARTITION-1
        assert struct.unpack_from('<II',new_vat,136)==(1,1)
        assert len(new_map)==len(mapping)
        assert all(value==0xffffffff for value in new_map[len(original_map):])
        # Only root and keep need replacement FEs; removed directories
        # never consume another metadata sector.
        assert len(removed)-len(grown)==(2+1+(2 if external else 0))*B
        out=root/f'vat-batch-{external}-two'
        check_disc(inspector,image,out)
        assert sorted(p.name for p in out.iterdir())==['keep']
        assert (out/'keep').read_bytes()==small.read_bytes()
        for args in (
            ('batch','add','valid.txt',small,'add','missing/child',small),
            ('batch','add','valid.txt',small,'add','VALID.TXT',small),
            ('batch','delete','keep','add','keep/child',small)):
            run(editor,image,*args,success=False)
            assert image.read_bytes()==removed
            assert not list(root.glob('.iso-wcx-edit-*'))
        # Require the actual EditCancelled result (3), not merely any
        # error. The callback observes growth in the private stage, so
        # this exercises rollback after append has begun, independently
        # of copy-on-write support and the number of progress ticks.
        cancelled=run(editor,image,'batchcancelstaged',
                      'mkdir','NEW','add','NEW/large',big,success=False)
        assert cancelled.returncode==3, cancelled.stderr
        assert image.read_bytes()==removed
        assert not list(root.glob('.iso-wcx-edit-*'))
        # Valid prefix of a batch must not commit when final capacity fails.
        limited=vat_append_image(capacity=253,external_table=external)
        image.write_bytes(limited)
        run(editor,image,'batch','add','new',small,'add','large',big,success=False)
        assert image.read_bytes()==limited
        assert not list(root.glob('.iso-wcx-edit-*'))


def test_vat_large_directories(editor,inspector,root,image,replacement):
    import binascii
    for external in (False,True):
        initial=vat_append_image(capacity=8192,external_table=external)
        image.write_bytes(initial)
        replacement.write_bytes(b'BODY')
        names=[f'F{i:03d}-'+'x'*61+'.TXT' for i in range(70)]
        def view(data):
            at=len(data)-B
            n=struct.unpack_from('<Q',data,at+56)[0]
            if struct.unpack_from('<H',data,at+34)[0]==3:
                vat=data[at+176:at+176+n]
            else:
                length,lba=struct.unpack_from('<II',data,at+176)
                assert length==n
                vat=data[(PARTITION+lba)*B:(PARTITION+lba)*B+n]
            h=struct.unpack_from('<H',vat,0)[0]
            return vat,struct.unpack_from('<'+'I'*((n-h)//4),vat,h)
        def directory(data,mapping,logical):
            at=(PARTITION+mapping[logical])*B
            fe=data[at:at+B]
            n=struct.unpack_from('<Q',fe,56)[0]
            mode=struct.unpack_from('<H',fe,34)[0]
            if mode==3:
                body=fe[176:176+n];lbas=[]
            else:
                assert mode==0 and struct.unpack_from('<I',fe,172)[0]==8
                size,start=struct.unpack_from('<II',fe,176)
                assert size==n
                lbas=list(range(start,start+(size+B-1)//B))
                body=b''.join(data[(PARTITION+mapping[x])*B:(PARTITION+mapping[x]+1)*B] for x in lbas)[:n]
                assert struct.unpack_from('<Q',fe,64)[0]==len(lbas)
            children={}
            p=0;crossed=False
            while p<len(body):
                count=(38+body[p+19]+3)&~3
                assert struct.unpack_from('<I',body,p+12)[0]==(lbas[p//B] if lbas else logical)
                assert struct.unpack_from('<H',body,p+8)[0]==binascii.crc_hqx(body[p+16:p+count],0)
                crossed|=p%B+count>B
                if body[p+19]:
                    name=body[p+39:p+38+body[p+19]].decode('ascii')
                    children[name]=struct.unpack_from('<I',body,p+24)[0]
                p+=count
            assert p==n
            return children,lbas,crossed
        args=['batch','mkdir','BIG']
        for name in names:args+=['add','BIG/'+name,replacement]
        for name in names[:25]:args+=['add',name,replacement]
        run(editor,image,*args)
        grown=image.read_bytes()
        vat,mapping=view(grown)
        assert grown[:len(initial)]==initial
        assert struct.unpack_from('<I',vat,132)[0]==len(initial)//B-PARTITION-1
        root_children,root_data,_=directory(grown,mapping,1)
        child=root_children['BIG']
        contents,child_data,crossed=directory(grown,mapping,child)
        assert set(contents)==set(names) and len(child_data)>=3 and crossed
        assert len(root_data)>=2
        out=root/f'vat-large-{external}-1'
        check_disc(inspector,image,out)
        assert len(list((out/'BIG').iterdir()))==len(names)
        assert all((out/'BIG'/name).read_bytes()==b'BODY' for name in names)
        # Cancellation after staging grows must also roll back an
        # external directory relocation, not just a small inline append.
        cancelled=run(editor,image,'batchcancelstaged',
                      'add','BIG/EXTRA.BIN',replacement,
                      'delete','BIG/'+names[0],success=False)
        assert cancelled.returncode==3, cancelled.stderr
        assert image.read_bytes()==grown
        assert not list(root.glob('.iso-wcx-edit-*'))
        # Reopen external directories, grow and then compact back to inline.
        run(editor,image,'batch','add','BIG/EXTRA.BIN',replacement,
            'delete','BIG/'+names[0],'delete',names[0])
        updated=image.read_bytes()
        _,m2=view(updated)
        _,child_data2,_=directory(updated,m2,child)
        assert updated[:len(grown)]==grown
        assert all(m2[x]==0xffffffff for x in root_data+child_data)
        assert child_data2 and min(child_data2)>=len(mapping)
        args=['batch']
        for name in names[1:]:args+=['delete','BIG/'+name]
        for name in names[1:25]:args+=['delete',name]
        run(editor,image,*args)
        shrunk=image.read_bytes()
        vat,m3=view(shrunk)
        assert shrunk[:len(updated)]==updated
        _,data3,_=directory(shrunk,m3,1)
        contents,data4,_=directory(shrunk,m3,child)
        assert not data3 and not data4 and set(contents)=={'EXTRA.BIN'}
        assert all(m3[x]==0xffffffff for x in child_data2)
        out=root/f'vat-large-{external}-2'
        check_disc(inspector,image,out)
        assert (out/'BIG'/'EXTRA.BIN').read_bytes()==b'BODY'
        assert sorted(p.name for p in out.iterdir())==['BIG','hello','keep']
        assert sorted(p.name for p in (out/'BIG').iterdir())==['EXTRA.BIN']
        # Delete a complete external subtree with an overlapping
        # explicit child selection. No doomed directory FE or body is
        # appended; only the surviving parent's body and FE are remapped.
        image.write_bytes(grown)
        cancelled=run(editor,image,'batchcancelstaged','delete','BIG',
                      'delete','BIG/'+names[0],success=False)
        assert cancelled.returncode==3, cancelled.stderr
        assert image.read_bytes()==grown
        assert not list(root.glob('.iso-wcx-edit-*'))
        run(editor,image,'batch','delete','BIG','delete','BIG/'+names[0])
        removed=image.read_bytes()
        vat,m4=view(removed)
        assert removed[:len(grown)]==grown
        assert struct.unpack_from('<I',vat,132)[0]==len(grown)//B-PARTITION-1
        assert struct.unpack_from('<II',vat,136)==(27,1)
        # Use the original tree's mapping for all removed objects.
        old_contents,old_child_data,_=directory(grown,mapping,child)
        assert all(m4[x]==0xffffffff for x in [child,*old_contents.values(),*old_child_data,*root_data])
        surviving,new_root_data,_=directory(removed,m4,1)
        assert set(surviving)=={'hello','keep',*names[:25]}
        assert all(surviving[name]==root_children[name] for name in surviving)
        assert len(removed)-len(grown)==(len(new_root_data)+1+1+(2 if external else 0))*B
        out=root/f'vat-large-{external}-recursive'
        check_disc(inspector,image,out)
        assert sorted(p.name for p in out.iterdir())==sorted(surviving)
        assert all((out/name).read_bytes()==b'BODY' for name in names[:25])
        # Corrupt an external directory's ShortAD to point at the root FE.
        malformed=bytearray(grown)
        at=(PARTITION+mapping[child])*B
        p32(malformed,at+180,1)
        p16(malformed,at+8,binascii.crc_hqx(malformed[at+16:at+184],0))
        checksum(malformed,at)
        image.write_bytes(malformed)
        run(editor,image,'add','BIG/NEW',replacement,success=False)
        assert image.read_bytes()==malformed
        assert not list(root.glob('.iso-wcx-edit-*'))


def test_vat_recursive(editor,inspector,root,image,replacement):
    replacement.write_bytes(b'selected subtree')
    for external in (False,True):
        initial=vat_append_image(capacity=8192,external_table=external)
        image.write_bytes(initial)
        run(editor,image,'batch','mkdir','A','mkdir','A/B',
            'mkdir','A/B/C','mkdir','AB',
            'add','A/B/C/deep.txt',replacement,
            'add','A/file.txt',replacement,
            'add','AB/keep.txt',replacement,
            'add','A-KEEP.txt',replacement)
        before=image.read_bytes()
        for args in (
            ('batch','delete','A','add','A/B/C/new.txt',replacement),
            ('batch','delete','A','delete','A/B/missing.txt'),
            ('batch','delete','A','delete','a'),
            ('batch','delete','A','mkdir','A/NEW')):
            run(editor,image,*args,success=False)
            assert image.read_bytes()==before
        # One directory-only Delete must remove its descendants, but
        # not an unrelated entry sharing its textual prefix.
        run(editor,image,'delete','A')
        after=image.read_bytes()
        assert after[:len(before)]==before
        # Only the surviving root FE and new VAT (plus external VAT
        # data) are appended. No retired descendant is rewritten.
        assert len(after)-len(before)==(2+(2 if external else 0))*B
        out=root/f'vat-recursive-{external}'
        check_disc(inspector,image,out)
        assert {p.relative_to(out).as_posix() for p in out.rglob('*') if p.is_dir()}=={'AB'}
        assert {p.relative_to(out).as_posix():p.read_bytes() for p in out.rglob('*') if p.is_file()}=={
            'hello':b'world','keep':b'keep me',
            'AB/keep.txt':replacement.read_bytes(),'A-KEEP.txt':replacement.read_bytes()}
        assert not list(root.glob('.iso-wcx-edit-*'))


def test_vat_150(editor,inspector,root,image,replacement):
    """Legacy trailer, type-0 ICB and zero implementation-use FID IDs."""
    import binascii
    def seal(data,at,length):
        p16(data,at+10,length-16)
        p16(data,at+8,binascii.crc_hqx(data[at+16:at+length],0))
        checksum(data,at)

    def legacy_image(external):
        raw=vat_append_image(capacity=8192,external_table=external)
        # Independent conversion of an open sequential fixture to the
        # UDF 1.50 structures. Keep both volume descriptor sequences.
        raw[19*B+1:19*B+6]=b'NSR02'
        for index in (260,264):
            at=index*B
            raw[at+25:at+31]=b'+NSR02'
            seal(raw,at,512)
        for index in (261,265):
            at=index*B
            p16(raw,at+240,0x0150)
            p16(raw,at+474,0x0150)
            seal(raw,at,510)
        # No UDF 2.x FID UniqueID requirement in legacy format.
        at=301*B
        pos=at+176
        end=pos+struct.unpack_from('<I',raw,at+172)[0]
        while pos<end:
            count=(38+raw[pos+19]+3)&~3
            p32(raw,pos+32,0)
            seal(raw,pos,count)
            pos+=count
        seal(raw,at,end-at)
        fe=549*B
        count=600 if external else 4
        entries=bytearray(b'\xff'*(4*count))
        for i in range(4):p32(entries,4*i,i)
        entity=bytearray(32)
        entity[1:23]=b'*UDF Virtual Alloc Tbl'
        p16(entity,24,0x0150)
        entity[26:28]=b'\x04\x00'
        table=entries+entity+struct.pack('<I',0xffffffff)
        raw[fe+27]=0
        p16(raw,fe+48,0)
        raw[fe+176:fe+B]=bytes(B-176)
        p64(raw,fe+56,len(table))
        if external:
            start=547*B
            raw[start:fe]=table.ljust(2*B,b'\0')
            p16(raw,fe+34,0);p64(raw,fe+64,2)
            p32(raw,fe+172,8);p32(raw,fe+176,len(table));p32(raw,fe+180,247)
            seal(raw,fe,184)
        else:
            p16(raw,fe+34,3);p64(raw,fe+64,0)
            p32(raw,fe+172,len(table));raw[fe+176:fe+176+len(table)]=table
            seal(raw,fe,176+len(table))
        return raw,bytes(entity)

    def view(data):
        fe=len(data)-B
        assert data[fe+27]==0
        assert struct.unpack_from('<H',data,fe+48)[0]==0
        size=struct.unpack_from('<Q',data,fe+56)[0]
        if struct.unpack_from('<H',data,fe+34)[0]==3:
            at=fe+176
        else:
            length,lba=struct.unpack_from('<II',data,fe+176)
            assert size==length
            at=(PARTITION+lba)*B
        table=data[at:at+size]
        assert len(table)>=40 and (len(table)-36)%4==0
        return table,struct.unpack_from('<'+'I'*((len(table)-36)//4),table),at

    big=root/'vat150-bulk.bin'
    big.write_bytes(b'Legacy sequential data'*2000)
    for external in (False,True):
        raw,entity=legacy_image(external)
        image.write_bytes(raw)
        initial_table,initial_map,_=view(raw)
        assert initial_table[-36:-4]==entity
        replacement.write_bytes(b'new legacy file')
        before=image.read_bytes()
        run(editor,image,'batch','mkdir','TREE','mkdir','TREE/SUB',
            'add','TREE/SUB/BIG.BIN',big,'add','hello',replacement,
            'delete','keep')
        after=image.read_bytes()
        table,mapping,_=view(after)
        assert after[:len(before)]==before
        assert table[-36:-4]==entity
        assert struct.unpack_from('<I',table,len(table)-4)[0]==len(before)//B-PARTITION-1
        assert len(mapping)==len(initial_map)+3 and mapping[3]==0xffffffff
        assert struct.unpack_from('<Q',after,len(after)-B+160)[0]>18
        out=root/f'vat150-{external}-created'
        check_disc(inspector,image,out)
        assert (out/'hello').read_bytes()==replacement.read_bytes()
        assert (out/'TREE'/'SUB'/'BIG.BIN').read_bytes()==big.read_bytes()
        assert not (out/'keep').exists()
        # Retire the entire new tree in one VAT transaction.
        run(editor,image,'delete','TREE')
        removed=image.read_bytes()
        table,mapping2,_=view(removed)
        assert removed[:len(after)]==after
        assert table[-36:-4]==entity
        assert struct.unpack_from('<I',table,len(table)-4)[0]==len(after)//B-PARTITION-1
        assert all(x==0xffffffff for x in mapping2[len(initial_map):])
        out=root/f'vat150-{external}-deleted'
        check_disc(inspector,image,out)
        assert sorted(p.name for p in out.iterdir())==['hello']
        # Preserve the original revision while switching to external
        # table storage. Force a near-full inline VAT on a fresh image.
        if not external:
            fresh,_=legacy_image(False)
            fe=549*B
            original_table,_,_=view(fresh)
            table=original_table[:-36]+b'\xff'*(B-176-len(original_table))+original_table[-36:]
            assert len(table)==B-176
            fresh[fe+176:fe+B]=table
            p64(fresh,fe+56,len(table));p32(fresh,fe+172,len(table))
            seal(fresh,fe,B)
            image.write_bytes(fresh)
            run(editor,image,'add','NEW.BIN',replacement)
            grown=image.read_bytes()
            table,_,_=view(grown)
            assert grown[:len(fresh)]==fresh
            assert struct.unpack_from('<H',grown,len(grown)-B+34)[0]==0
            assert len(table)==B-176+4 and table[-36:-4]==entity
        image.write_bytes(removed)
        cancelled=run(editor,image,'batchcancelstaged','add','CANCEL.BIN',big,success=False)
        assert cancelled.returncode==3
        assert image.read_bytes()==removed
        # Reject invalid legacy EntityID, suffix revision, a self-linked
        # previous transaction, and a VAT ICB from the wrong revision.
        for defect in ('identifier','revision','previous','type'):
            bad=bytearray(raw)
            table,_,at=view(bad)
            fe=len(bad)-B
            if defect=='identifier':bad[at+len(table)-35]^=1
            elif defect=='revision':p16(bad,at+len(table)-12,0x0201)
            elif defect=='previous':p32(bad,at+len(table)-4,len(bad)//B-PARTITION-1)
            else:bad[fe+27]=248
            if not external:seal(bad,fe,176+len(table))
            elif defect=='type':seal(bad,fe,184)
            image.write_bytes(bad)
            run(editor,image,'add','hello',replacement,success=False)
            assert image.read_bytes()==bad
        assert not list(root.glob('.iso-wcx-edit-*'))


def test_vat_bridge(editor,inspector,root,image,replacement):
    from test_iso_edit import fixture, both, read_image
    from test_images import iso_record
    bridge=root/'vat-split.iso'
    raw=vat_append_image(capacity=8192,external_table=True)
    optical=fixture(boot=True,boot_efi=True)
    raw[16*B:19*B]=optical[16*B:19*B]
    raw[20*B:22*B]=optical[20*B:22*B]
    raw[24*B:27*B]=optical[24*B:27*B]
    both(raw,16*B+80,len(raw)//B)
    p16(raw,24*B+38,4);p16(raw,24*B+102,4)
    bridge.write_bytes(raw)
    iso_before=read_image(bridge)
    payload=b'old recorded payload'*400
    replacement.write_bytes(payload)
    run(editor,bridge,'batch','mkdir','TREE','add','TREE/FILE.BIN',replacement)
    before=bridge.read_bytes()
    assert before[:len(raw)]==raw
    assert read_image(bridge)==iso_before
    # An equal-length physical replacement must append, not patch the
    # old VAT transaction's data. Verify exact preservation of all bytes.
    replacement.write_bytes(b'N'*len(payload))
    run(editor,bridge,'add','TREE/FILE.BIN',replacement)
    after=bridge.read_bytes()
    assert after[:len(before)]==before and len(after)>len(before)
    assert read_image(bridge)==iso_before
    out=root/'vat-bridge-extract'
    check_disc(inspector,bridge,out)
    assert (out/'TREE'/'FILE.BIN').read_bytes()==replacement.read_bytes()
    assert (out/'hello').read_bytes()==b'world'
    for args in (('add','HELLO.TXT',replacement),('delete','HELLO.TXT'),
                 ('mkdir','HELLO.TXT/CHILD')):
        run(editor,bridge,*args,success=False)
        assert bridge.read_bytes()==after
    cancelled=run(editor,bridge,'batchcancelstaged','add','TREE/ANOTHER.BIN',
                  replacement,success=False)
    assert cancelled.returncode==3
    assert bridge.read_bytes()==after
    run(editor,bridge,'delete','TREE')
    deleted=bridge.read_bytes()
    assert deleted[:len(after)]==after and read_image(bridge)==iso_before
    out=root/'vat-bridge-deleted'
    check_disc(inspector,bridge,out)
    assert sorted(p.name for p in out.iterdir())==['hello','keep']
    # A mirrored name is not a split namespace, even with different
    # physical extents. Neither resize nor equal-size paths may edit it.
    bad=bytearray(after)
    pos=20*B
    dots=iso_record(20,B,2,b'\x00')+iso_record(20,B,2,b'\x01')
    record=dots+iso_record(21,5,0,b'HELLO;1')
    bad[pos:pos+B]=record.ljust(B,b'\x00')
    bridge.write_bytes(bad)
    run(editor,bridge,'add','TREE/FILE.BIN',replacement,success=False)
    assert bridge.read_bytes()==bad
    # Unbounded boot entries also prevent append.
    bad=bytearray(raw);p16(bad,24*B+38,0)
    bridge.write_bytes(bad)
    run(editor,bridge,'add','OTHER.BIN',replacement,success=False)
    assert bridge.read_bytes()==bad
    assert not list(root.glob('.iso-wcx-edit-*'))


def test_vat_shared_bridge(editor,inspector,root,image,replacement):
    from test_iso_edit import fixture, both, read_image
    from test_images import iso_record
    import binascii
    bridge=root/'vat-shared.iso'
    for joliet,gpt,external in ((False,False,True),(True,False,True),
                                (False,True,False),(False,True,True),
                                (True,True,False),(True,True,True)):
        raw=vat_append_image(capacity=8192,external_table=external)
        optical=fixture(joliet=joliet,boot=not joliet,boot_efi=not joliet)
        raw[16*B:19*B]=optical[16*B:19*B]
        if not joliet:
            raw[24*B:27*B]=optical[24*B:27*B]
            p16(raw,24*B+38,4);p16(raw,24*B+102,4)
        # Shared UDF file "hello" has a single physical long_ad.
        # The ordinary ISO records below reference precisely that data.
        fe=302*B
        raw[fe+176:fe+B]=bytes(B-176)
        p16(raw,fe+34,1);p64(raw,fe+56,5);p64(raw,fe+64,1)
        p32(raw,fe+172,16);p32(raw,fe+176,5);p32(raw,fe+180,4)
        p16(raw,fe+10,176)
        p16(raw,fe+8,binascii.crc_hqx(raw[fe+16:fe+192],0))
        checksum(raw,fe)
        raw[304*B:304*B+5]=b'world'
        dirs=[20,22] if joliet else [20]
        fields=[]
        for sector in dirs:
            at=sector*B
            dots=iso_record(sector,B,2,b'\x00')+iso_record(sector,B,2,b'\x01')
            label='hello;1'.encode('utf-16-be') if sector==22 else b'HELLO;1'
            data=dots+iso_record(304,5,0,label)
            raw[at:at+B]=data.ljust(B,b'\x00')
            fields.append((at+len(dots)+2,16))
        descriptors=[16,17] if joliet else [16]
        for sector in descriptors:
            both(raw,sector*B+80,len(raw)//B)
            fields.append((sector*B+80,8))
        if gpt:
            if joliet:raw[26*B:27*B]=b'E'*B
            vat_gpt_envelope(raw)
        bridge.write_bytes(raw)
        def assert_prefix(old,new,allowed):
            restored=bytearray(new[:len(old)])
            for at,n in allowed:restored[at:at+n]=old[at:at+n]
            if gpt:
                import zlib
                restored[458:462]=old[458:462]
                for at,n in ((16,4),(32,8),(48,8)):
                    restored[512+at:512+at+n]=old[512+at:512+at+n]
                retired=len(old)-33*512
                assert not any(new[retired:len(old)])
                restored[retired:]=old[retired:]
                last=len(new)//512-1
                assert struct.unpack_from('<I',new,458)[0]==last
                entries=old[1024:1024+16384]
                for here,other,table in ((1,last,2),(last,1,last-32)):
                    header=bytearray(new[here*512:(here+1)*512])
                    assert header[:8]==b'EFI PART'
                    assert header[56:72]==old[512+56:512+72]
                    assert struct.unpack_from('<QQQQ',header,24)==(here,other,34,last-33)
                    assert struct.unpack_from('<QIII',header,72)==(table,128,128,zlib.crc32(entries))
                    crc=struct.unpack_from('<I',header,16)[0]
                    p32(header,16,0)
                    assert crc==zlib.crc32(header[:92])
                    assert new[table*512:table*512+16384]==entries
                for sector in descriptors:
                    assert struct.unpack_from('<I',new,sector*B+80)[0]==len(new)//B-9
                assert new[26*B:27*B]==old[26*B:27*B]
                fe=len(new)-10*B
                assert new[fe+27]==248
                assert struct.unpack_from('<I',new,fe+12)[0]==fe//B-PARTITION
                assert not any(new[fe+B:len(new)-33*512])
            assert restored==old
        # Same size, larger, then tiny shared replacements. Small
        # replacements must not become inline data inaccessible to ISO.
        for k,body in enumerate((b'NEW!!',b'longer data'*1000,b'x')):
            before=bridge.read_bytes()
            replacement.write_bytes(body)
            run(editor,bridge,'add','hello',replacement)
            after=bridge.read_bytes()
            assert len(after)>len(before)
            assert_prefix(before,after,fields)
            assert after[304*B:304*B+5]==b'world'
            assert read_image(bridge)=={'HELLO':body}
            if joliet:assert read_image(bridge,True)=={'hello':body}
            out=root/f'vat-shared-{joliet}-{gpt}-{external}-{k}'
            check_disc(inspector,bridge,out)
            assert (out/'hello').read_bytes()==body
            assert (out/'keep').read_bytes()==b'keep me'
            unchanged_end=len(before)-(33*512 if gpt else 0)
            assert after[256*B:unchanged_end]==before[256*B:unchanged_end]
        before=bridge.read_bytes()
        for args in (('batch','add','hello',replacement,'add','NEW.BIN',replacement),
                     ('mkdir','hello')):
            run(editor,bridge,*args,success=False)
            assert bridge.read_bytes()==before
        cancelled=run(editor,bridge,'batchcancelstaged','delete','hello',success=False)
        assert cancelled.returncode==3
        assert bridge.read_bytes()==before
        run(editor,bridge,'delete','hello')
        deleted=bridge.read_bytes()
        assert_prefix(before,deleted,[(x*B,B) for x in dirs]+[(x*B+80,8) for x in descriptors])
        assert read_image(bridge)=={}
        if joliet:assert read_image(bridge,True)=={}
        out=root/f'vat-shared-deleted-{joliet}-{gpt}-{external}'
        check_disc(inspector,bridge,out)
        assert sorted(p.name for p in out.iterdir())==['keep']
        # A same-name ISO entry with different extent is not shared.
        bad=bytearray(raw)
        p=fields[0][0]
        both(bad,p,305)
        bridge.write_bytes(bad)
        run(editor,bridge,'add','hello',replacement,success=False)
        assert bridge.read_bytes()==bad
        if gpt:
            for offset in (-512+16,-9*B,-10*B+4):
                bad=bytearray(raw)
                bad[offset]^=1
                bridge.write_bytes(bad)
                run(editor,bridge,'add','hello',replacement,success=False)
                assert bridge.read_bytes()==bad
            # A CRC-valid EFI partition alias of the original shared
            # payload must not authorize unlink or replacement.
            bad=vat_gpt_envelope(bytearray(raw[:-9*B]),efi_lba=304)
            bridge.write_bytes(bad)
            for args in (('add','hello',replacement),('delete','hello')):
                run(editor,bridge,*args,success=False)
                assert bridge.read_bytes()==bad
        assert not list(root.glob('.iso-wcx-edit-*'))


def vat_gpt_envelope(raw,efi_lba=26):
    import zlib
    raw.extend(bytes(9*B))
    last=len(raw)//512-1
    raw[510:512]=b'\x55\xaa'
    raw[450]=0xee
    p32(raw,454,1);p32(raw,458,last)
    entries=bytearray(128*128)
    entries[:16]=bytes.fromhex('28732ac11ff8d211ba4b00a0c93ec93b')
    entries[16:32]=bytes(range(1,17))
    p64(entries,32,efi_lba*4);p64(entries,40,efi_lba*4+3)
    for here,other,table in ((1,last,2),(last,1,last-32)):
        raw[table*512:table*512+len(entries)]=entries
        h=bytearray(512)
        h[:8]=b'EFI PART'
        p32(h,8,0x10000);p32(h,12,92)
        p64(h,24,here);p64(h,32,other)
        p64(h,40,34);p64(h,48,last-33)
        h[56:72]=bytes(range(16,32))
        p64(h,72,table);p32(h,80,128);p32(h,84,128)
        p32(h,88,zlib.crc32(entries))
        p32(h,16,zlib.crc32(h[:92]))
        raw[here*512:(here+1)*512]=h
    return raw


def test_vat_mirrored_tree(editor,inspector,root,image,replacement):
    from test_iso_edit import fixture, both, read_image, validate_path_tables
    from test_images import iso_record
    import binascii
    bridge=root/'vat-mirrored-tree.iso'
    for joliet in (False,True):
        for external,envelope in ((False,'plain'),(True,'plain'),
                                  (False,'mbr'),(True,'mbr'),
                                  (False,'gpt'),(True,'gpt')):
            mbr=envelope=='mbr'
            gpt=envelope=='gpt'
            trailer=9 if gpt else 0
            raw=vat_append_image(capacity=8192,external_table=external)
            # Remove the independent second file from this synthetic
            # namespace, leaving an exactly mirrored regular file.
            fe=301*B
            end=176+40+44
            raw[fe+end:fe+B]=bytes(B-end)
            p64(raw,fe+56,end-176);p32(raw,fe+172,end-176)
            p16(raw,fe+10,end-16)
            p16(raw,fe+8,binascii.crc_hqx(raw[fe+16:fe+end],0))
            checksum(raw,fe)
            vat_fe=549*B
            vat_at=547*B if external else vat_fe+176
            p32(raw,vat_at+136,1);p32(raw,vat_at+152+12,0xffffffff)
            if not external:
                p16(raw,vat_fe+8,binascii.crc_hqx(raw[vat_fe+16:vat_fe+344],0))
                checksum(raw,vat_fe)
            fe=302*B
            raw[fe+176:fe+B]=bytes(B-176)
            p16(raw,fe+34,1);p64(raw,fe+56,5);p64(raw,fe+64,1)
            p32(raw,fe+172,16);p32(raw,fe+176,5);p32(raw,fe+180,4)
            p16(raw,fe+10,176)
            p16(raw,fe+8,binascii.crc_hqx(raw[fe+16:fe+192],0))
            checksum(raw,fe)
            raw[304*B:304*B+5]=b'world'
            optical=fixture(joliet=joliet,boot=not joliet,boot_efi=not joliet)
            raw[16*B:19*B]=optical[16*B:19*B]
            if not joliet:
                raw[24*B:27*B]=optical[24*B:27*B]
                p16(raw,24*B+38,4);p16(raw,24*B+102,4)
            for sector in ([20,22] if joliet else [20]):
                label='hello;1'.encode('utf-16-be') if sector==22 else b'HELLO;1'
                body=iso_record(sector,B,2,b'\0')+iso_record(sector,B,2,b'\1')+iso_record(304,5,0,label)
                raw[sector*B:(sector+1)*B]=body.ljust(B,b'\0')
            descriptors=[16,17] if joliet else [16]
            for sector in descriptors:both(raw,sector*B+80,len(raw)//B)
            if mbr:
                # Ten optical sectors per cylinder. A separate EFI
                # partition at LBA 26 is immutable in both namespaces.
                raw[0:32]=bytes(range(32))
                raw[446:454]=bytes((0x80,0,1,0,0x17,9,4,54))
                p32(raw,454,0);p32(raw,458,len(raw)//512)
                raw[466]=0xef
                p32(raw,470,26*4);p32(raw,474,4)
                raw[510:512]=b'\x55\xaa'
                if joliet:raw[26*B:27*B]=b'E'*B
            if gpt:
                if joliet:raw[26*B:27*B]=b'E'*B
                vat_gpt_envelope(raw)
            bridge.write_bytes(raw)
            def verify(before,expected,number):
                after=bridge.read_bytes()
                assert len(after)>len(before)
                restored=bytearray(after[:len(before)])
                for sector in descriptors:
                    for at,n in ((80,8),(132,58)):
                        offset=sector*B+at
                        restored[offset:offset+n]=before[offset:offset+n]
                if mbr:
                    assert len(after)%(10*B)==0
                    restored[451:454]=before[451:454]
                    restored[458:462]=before[458:462]
                    sectors=len(after)//512
                    cylinder=min(sectors//40-1,1023)
                    assert after[451:454]==bytes((9,4|((cylinder>>2)&0xc0),cylinder&255))
                    assert struct.unpack_from('<I',after,458)[0]==sectors
                    assert after[26*B:27*B]==before[26*B:27*B]
                if gpt:
                    import zlib
                    restored[458:462]=before[458:462]
                    for at,n in ((16,4),(32,8),(48,8)):
                        restored[512+at:512+at+n]=before[512+at:512+at+n]
                    old_backup=len(before)-33*512
                    assert not any(after[old_backup:len(before)])
                    restored[old_backup:]=before[old_backup:]
                    last=len(after)//512-1
                    assert struct.unpack_from('<I',after,458)[0]==last
                    entries=before[1024:1024+16384]
                    for here,other,table in ((1,last,2),(last,1,last-32)):
                        header=bytearray(after[here*512:(here+1)*512])
                        assert header[:8]==b'EFI PART'
                        assert header[56:72]==before[512+56:512+72]
                        assert struct.unpack_from('<QQQQ',header,24)==(here,other,34,last-33)
                        assert struct.unpack_from('<QIII',header,72)==(table,128,128,zlib.crc32(entries))
                        crc=struct.unpack_from('<I',header,16)[0]
                        p32(header,16,0)
                        assert crc==zlib.crc32(header[:92])
                        assert after[table*512:table*512+16384]==entries
                    for vd in descriptors:
                        assert struct.unpack_from('<I',after,vd*B+80)[0]==len(after)//B-trailer
                    assert after[26*B:27*B]==before[26*B:27*B]
                assert restored==before
                fe=len(after)-(1+trailer)*B
                if gpt:assert not any(after[fe+B:len(after)-33*512])
                assert after[fe+27]==248
                assert struct.unpack_from('<I',after,fe+12)[0]==len(after)//B-PARTITION-1-trailer
                # All alignment padding must precede the new ISO
                # metadata reservation, not the final VAT ICB.
                vat_size=struct.unpack_from('<Q',after,fe+56)[0]
                if struct.unpack_from('<H',after,fe+34)[0]==0:
                    n,lba=struct.unpack_from('<II',after,fe+176)
                    assert n==vat_size
                    vat_at=(PARTITION+lba)*B
                    assert vat_at+((n+B-1)//B)*B==fe
                    reservation_end=vat_at
                else:
                    vat_at=fe+176
                    reservation_end=fe
                assert struct.unpack_from('<I',after,vat_at+132)[0]==len(before)//B-PARTITION-1-trailer
                # Every new path table/root record belongs to the
                # appended ISO metadata before the VAT table.
                for vd in descriptors:
                    at=vd*B
                    for field in (140,158):
                        lba=struct.unpack_from('<I',after,at+field)[0]
                        assert len(before)<=lba*B<reservation_end
                assert read_image(bridge)=={k.upper():v for k,v in expected.items()}
                if joliet:assert read_image(bridge,True)==expected
                validate_path_tables(bridge)
                out=root/f'vat-mirror-{joliet}-{external}-{envelope}-{number}'
                check_disc(inspector,bridge,out)
                files={p.relative_to(out).as_posix():p.read_bytes() for p in out.rglob('*') if p.is_file()}
                dirs={p.relative_to(out).as_posix()+'/':None for p in out.rglob('*') if p.is_dir()}
                assert {**files,**dirs}==expected
                return after
            replacement.write_bytes(b'TINY')
            before=bridge.read_bytes()
            run(editor,bridge,'batch','add','SUB/NEW.TXT',replacement,
                'mkdir','SUB','add','TOP.BIN',replacement)
            expected={'hello':b'world','SUB/':None,'SUB/NEW.TXT':b'TINY','TOP.BIN':b'TINY'}
            first=verify(before,expected,1)
            replacement.write_bytes(b'X'*8000)
            run(editor,bridge,'batch','add','SUB/NEW.TXT',replacement,
                'delete','TOP.BIN','add','SUB/SECOND.BIN',replacement)
            expected={'hello':b'world','SUB/':None,'SUB/NEW.TXT':replacement.read_bytes(),
                      'SUB/SECOND.BIN':replacement.read_bytes()}
            second=verify(first,expected,2)
            run(editor,bridge,'delete','SUB/NEW.TXT')
            del expected['SUB/NEW.TXT']
            third=verify(second,expected,3)
            cancelled=run(editor,bridge,'batchcancelstaged','add','SUB/ABORT.TXT',
                          replacement,success=False)
            assert cancelled.returncode==3
            assert bridge.read_bytes()==third
            # A failed member of a mirrored batch cannot silently create
            # UDF-only data or publish a partial ISO namespace.
            run(editor,bridge,'batch','add','OK.BIN',replacement,
                'add','MISSING/NEW.BIN',replacement,success=False)
            assert bridge.read_bytes()==third
            # Exercise a recursive removal spanning external UDF
            # directory blocks, repeated ISO remasters and overlapping
            # selections. A similarly prefixed sibling must survive.
            names=[f'F{j:03d}_'+'X'*58+'.BIN' for j in range(36)]
            args=['batch','mkdir','SUB/DEEP','mkdir','SUBKEEP',
                  'add','SUBKEEP/KEEP.BIN',replacement]
            for name in names:args+=['add','SUB/DEEP/'+name,replacement]
            run(editor,bridge,*args)
            expected.update({'SUB/DEEP/':None,'SUBKEEP/':None,
                             'SUBKEEP/KEEP.BIN':replacement.read_bytes()})
            expected.update({'SUB/DEEP/'+name:replacement.read_bytes() for name in names})
            fourth=verify(third,expected,4)

            def vat_snapshot(data):
                fe=len(data)-(1+trailer)*B
                size=struct.unpack_from('<Q',data,fe+56)[0]
                if struct.unpack_from('<H',data,fe+34)[0]==3:
                    table=data[fe+176:fe+176+size]
                else:
                    length,lba=struct.unpack_from('<II',data,fe+176)
                    assert length==size
                    table=data[(PARTITION+lba)*B:(PARTITION+lba)*B+size]
                header=struct.unpack_from('<H',table,0)[0]
                mapping=struct.unpack_from('<'+'I'*((size-header)//4),table,header)
                return table,mapping

            _,old_map=vat_snapshot(fourth)
            def sector(logical):
                at=(PARTITION+old_map[logical])*B
                return fourth[at:at+B]
            def children(logical):
                fe=sector(logical)
                size=struct.unpack_from('<Q',fe,56)[0]
                mode=struct.unpack_from('<H',fe,34)[0]
                data_lbas=[]
                if mode==3:
                    body=fe[176:176+size]
                else:
                    assert mode==0 and struct.unpack_from('<I',fe,172)[0]==8
                    length,first=struct.unpack_from('<II',fe,176)
                    assert length==size
                    data_lbas=list(range(first,first+(size+B-1)//B))
                    body=b''.join(sector(x) for x in data_lbas)[:size]
                entries={}
                at=0
                while at<len(body):
                    n=body[at+19]
                    count=(38+n+3)&~3
                    assert count<=len(body)-at
                    if n:
                        assert body[at+38]==8
                        label=body[at+39:at+38+n].decode('ascii')
                        entries[label]=(struct.unpack_from('<I',body,at+24)[0],
                                        body[at+18]==2)
                    at+=count
                assert at==len(body)
                return entries,data_lbas
            roots,_=children(1)
            retired=set()
            def collect(logical,is_dir):
                assert logical not in retired
                retired.add(logical)
                if is_dir:
                    entries,data_lbas=children(logical)
                    retired.update(data_lbas)
                    for child,is_child_dir in entries.values():
                        collect(child,is_child_dir)
            sub,kind=roots['SUB']
            collect(sub,kind)
            deep,_=children(sub)
            assert len(children(deep['DEEP'][0])[1])>=2
            assert len(retired)>len(names)+3

            for request in (
                ('batch','delete','SUB','add','SUB/NEW.BIN',replacement),
                ('batch','delete','SUB','delete','SUB/MISSING.BIN'),
                ('batch','delete','SUB','delete','sub')):
                run(editor,bridge,*request,success=False)
                assert bridge.read_bytes()==fourth
            cancelled=run(editor,bridge,'batchcancelstaged','delete','SUB',
                          'delete','SUB/DEEP/'+names[0],success=False)
            assert cancelled.returncode==3
            assert bridge.read_bytes()==fourth
            run(editor,bridge,'batch','delete','SUB',
                'delete','SUB/DEEP','delete','SUB/DEEP/'+names[0])
            expected={key:value for key,value in expected.items()
                      if not key.startswith('SUB/')}
            fifth=verify(fourth,expected,5)
            table,new_map=vat_snapshot(fifth)
            assert struct.unpack_from('<I',table,132)[0]==len(fourth)//B-PARTITION-1-trailer
            assert all(new_map[x]==0xffffffff for x in retired)
            assert new_map[roots['SUBKEEP'][0]]==old_map[roots['SUBKEEP'][0]]
            assert struct.unpack_from('<II',table,136)==(2,2)
            # Directory-only mirrored images must not lose editability
            # after removal of the last ordinary shared file.
            run(editor,bridge,'batch','delete','hello','delete','SUBKEEP/KEEP.BIN')
            sixth=verify(fifth,{'SUBKEEP/':None},6)
            run(editor,bridge,'add','SUBKEEP/NEW.BIN',replacement)
            seventh=verify(sixth,{'SUBKEEP/':None,'SUBKEEP/NEW.BIN':replacement.read_bytes()},7)
            if gpt:
                for offset in (-512+16,-9*B,-10*B+4):
                    bad=bytearray(seventh)
                    bad[offset]^=1
                    bridge.write_bytes(bad)
                    run(editor,bridge,'add','SUBKEEP/ABORT.BIN',replacement,success=False)
                    assert bridge.read_bytes()==bad
            if mbr:
                bad=bytearray(seventh)
                bad[453]^=1 # valid signature, wrong end cylinder
                bridge.write_bytes(bad)
                run(editor,bridge,'add','SUBKEEP/ABORT.BIN',replacement,success=False)
                assert bridge.read_bytes()==bad
                # Capacity sufficient for an ordinary mirrored append,
                # but not for rounding the transaction to an MBR cylinder.
                # For a one-byte replacement, the appended payload and FE
                # each need one sector, plus root/path tables per ISO
                # view and the final VAT table/ICB. No directory is dirty.
                minimal=1+1+(6 if joliet else 3)+(2 if external else 0)+1
                assert minimal%10!=0
                capacity=550-PARTITION+minimal
                limited=bytearray(raw)
                for sector in (260,264):
                    at=sector*B
                    p32(limited,at+192,capacity)
                    p16(limited,at+8,binascii.crc_hqx(limited[at+16:at+512],0))
                    checksum(limited,at)
                at=270*B
                p32(limited,at+88,capacity)
                p16(limited,at+8,binascii.crc_hqx(limited[at+16:at+96],0))
                checksum(limited,at)
                replacement.write_bytes(b'X')
                # Prove the same exact budget is enough without MBR
                # alignment, not merely that an arbitrary bad input fails.
                plain=bytearray(limited)
                plain[:16*B]=bytes(16*B)
                bridge.write_bytes(plain)
                run(editor,bridge,'add','hello',replacement)
                assert len(bridge.read_bytes())==len(plain)+minimal*B
                assert read_image(bridge)=={'HELLO':b'X'}
                bridge.write_bytes(limited)
                result=run(editor,bridge,'add','hello',replacement,success=False)
                detail=(result.stdout+result.stderr).decode(errors='replace')
                assert 'capacity' in detail.lower() and 'alignment' in detail.lower(),detail
                assert bridge.read_bytes()==limited
                assert not list(root.glob('.iso-wcx-edit-*'))
                # An independent EFI entry aliases the old live file.
                # Its historical bytes must not be unlinked/replaced.
                bad=bytearray(raw)
                p32(bad,470,304*4);p32(bad,474,4)
                bridge.write_bytes(bad)
                run(editor,bridge,'add','hello',replacement,success=False)
                assert bridge.read_bytes()==bad
            assert not list(root.glob('.iso-wcx-edit-*'))


def test_vat_partial_partitioned_transactions(editor,inspector,root,image,replacement):
    from test_iso_edit import fixture, both, read_image, validate_path_tables
    from test_images import iso_record
    from test_iso_over4gb import records
    import zlib
    bridge=root/'vat-partial-partitioned.iso'
    private=root/'vat-private-source.bin'
    private.write_bytes(b'private content')
    base_payload=b'BASE-GPT-SHARED-PAYLOAD!'*400
    for joliet in (False,True):
        for external,envelope,iso_only in (
            (external,envelope,iso_only)
            for external in (False,True) for envelope in ('gpt','mbr')
            for iso_only in (False,True)
        ):
            gpt=envelope=='gpt'
            # Seed MBR through the established split-namespace writer so
            # the last VAT ICB remains at EOF with real cylinder padding.
            # Then independently master COMMON/BASE.BIN in the ISO view;
            # the root's hello/keep and COMMON/PRIVATE.BIN stay UDF-only.
            large_case=iso_only and ((gpt and joliet and external) or
                                      (not gpt and not joliet and not external))
            capacity=80000 if large_case else 8192
            seed=vat_append_image(capacity=capacity,external_table=external)
            seed_path=image if gpt else bridge
            if not gpt:
                optical=fixture(boot=True,boot_efi=True)
                seed[16*B:19*B]=optical[16*B:19*B]
                seed[20*B:22*B]=optical[20*B:22*B]
                seed[24*B:27*B]=optical[24*B:27*B]
                both(seed,16*B+80,len(seed)//B)
                p16(seed,24*B+38,4);p16(seed,24*B+102,4)
                assert len(seed)==550*B
                seed[0:32]=bytes(range(32))
                seed[446:454]=bytes((0x80,0,1,0,0x17,9,4,54))
                p32(seed,454,0);p32(seed,458,len(seed)//512)
                seed[466]=0xef
                p32(seed,470,26*4);p32(seed,474,4)
                seed[510:512]=b'\x55\xaa'
            seed_path.write_bytes(seed)
            replacement.write_bytes(base_payload)
            seed_args=['batch','mkdir','COMMON','add','COMMON/BASE.BIN',replacement,
                       'add','COMMON/PRIVATE.BIN',private,'mkdir','OTHER']
            if iso_only:seed_args+=['mkdir','COMMON/ISOSUB']
            run(editor,seed_path,*seed_args)
            raw=bytearray(seed_path.read_bytes())
            at=raw.find(base_payload)
            assert at>=0 and at%B==0 and raw.find(base_payload,at+1)==-1
            fragmented=iso_only and external
            tail_lba=at//B+1
            if fragmented:
                # Build two genuine physical long_ad runs independently.
                # The tail goes to an unused sector range in the seed
                # partition, *before* the first run in physical order.
                import binascii
                tail_lba=400
                tail=base_payload[B:]
                rounded=(len(tail)+B-1)//B*B
                assert raw[tail_lba*B:tail_lba*B+rounded]==bytes(rounded)
                raw[tail_lba*B:tail_lba*B+len(tail)]=tail
                matches=[pos for pos in range(550*B,len(raw),B)
                         if struct.unpack_from('<H',raw,pos)[0]==261
                         and raw[pos+27]==5
                         and struct.unpack_from('<H',raw,pos+34)[0]==1
                         and struct.unpack_from('<Q',raw,pos+56)[0]==len(base_payload)
                         and struct.unpack_from('<I',raw,pos+172)[0]==16
                         and struct.unpack_from('<II',raw,pos+176)==
                             (len(base_payload),at//B-PARTITION)]
                fe_at,=matches
                p32(raw,fe_at+172,32)
                p32(raw,fe_at+176,B)
                raw[fe_at+192:fe_at+208]=bytes(16)
                p32(raw,fe_at+192,len(tail))
                p32(raw,fe_at+196,tail_lba-PARTITION)
                p16(raw,fe_at+10,208-16)
                p16(raw,fe_at+8,binascii.crc_hqx(raw[fe_at+16:fe_at+208],0))
                checksum(raw,fe_at)
            optical=fixture(joliet=joliet,boot=not joliet,boot_efi=not joliet)
            raw[16*B:19*B]=optical[16*B:19*B]
            if not joliet:
                raw[24*B:27*B]=optical[24*B:27*B]
                p16(raw,24*B+38,4);p16(raw,24*B+102,4)
            else:raw[26*B:27*B]=b'E'*B
            descriptors=[16,17] if joliet else [16]
            iso_expected={}
            alias_fields=[]
            chain_fields=[]
            shared_chain_fields=[]
            if iso_only:
                raw[34*B:34*B+8]=b'ISO only'
                raw[35*B:35*B+9]=b'ISO root!'
                raw[38*B:38*B+8]=b'ISO tree'
                raw[39*B:40*B]=b'M'*B
                raw[41*B:41*B+7]=b'last AD'
                iso_expected={'ONLY/CHAIN.BIN':b'M'*B+b'last AD',
                              'COMMON/ISOSUB/KEEP.BIN':b'ISO only',
                              'ISO_ROOT.BIN':b'ISO root!',
                              'ONLY/':None,'ONLY/KEEP.BIN':b'ISO tree'}
            for vd in descriptors:
                view=vd==17
                parent=22 if view else 20
                child=31 if view else 30
                def name(v):return v.encode('utf-16-be' if view else 'ascii')
                directory=iso_record(parent,B,2,b'\0')+iso_record(parent,B,2,b'\1')
                directory+=iso_record(child,B,2,name('COMMON'))
                if iso_only:
                    alias_fields.append(parent*B+len(directory)+2)
                    directory+=iso_record(35,9,0,name('ISO_ROOT.BIN;1'))
                    only=37 if view else 36
                    directory+=iso_record(only,B,2,name('ONLY'))
                    only_data=iso_record(only,B,2,b'\0')+iso_record(parent,B,2,b'\1')
                    only_data+=iso_record(39,B,0x80,name('CHAIN.BIN;1'))
                    chain_fields.append(only*B+len(only_data)+2)
                    continuation=iso_record(41,7,0,name('CHAIN.BIN;1'))
                    continuation[18]=125
                    only_data+=continuation
                    only_data+=iso_record(38,8,0,name('KEEP.BIN;1'))
                    raw[only*B:(only+1)*B]=only_data.ljust(B,b'\0')
                raw[parent*B:(parent+1)*B]=directory.ljust(B,b'\0')
                directory=iso_record(child,B,2,b'\0')+iso_record(parent,B,2,b'\1')
                if iso_only:
                    # Different descriptor boundaries are legal when the
                    # complete logical mapping agrees with UDF.
                    directory+=iso_record(at//B,B,0x80,name('BASE.BIN;1'))
                    shared_chain_fields.append(child*B+len(directory)+2)
                    if fragmented:
                        directory+=iso_record(tail_lba,B,0x80,name('BASE.BIN;1'))
                        directory+=iso_record(tail_lba+1,len(base_payload)-2*B,0,name('BASE.BIN;1'))
                    else:
                        directory+=iso_record(tail_lba,len(base_payload)-B,0,name('BASE.BIN;1'))
                else:
                    directory+=iso_record(at//B,len(base_payload),0,name('BASE.BIN;1'))
                if iso_only:
                    sub=33 if view else 32
                    directory+=iso_record(sub,B,2,name('ISOSUB'))
                    sub_data=iso_record(sub,B,2,b'\0')+iso_record(child,B,2,b'\1')
                    sub_data+=iso_record(34,8,0,name('KEEP.BIN;1'))
                    raw[sub*B:(sub+1)*B]=sub_data.ljust(B,b'\0')
                raw[child*B:(child+1)*B]=directory.ljust(B,b'\0')
                both(raw,vd*B+80,len(raw)//B)
            if gpt:vat_gpt_envelope(raw)
            else:assert len(raw)%(10*B)==0
            bridge.write_bytes(raw)
            expected={'COMMON/':None,'COMMON/BASE.BIN':base_payload}
            if iso_only:expected['COMMON/ISOSUB/']=None
            assert read_image(bridge)=={**expected,**iso_expected}
            if joliet:assert read_image(bridge,True)=={**expected,**iso_expected}
            if iso_only:
                shared_sections=[(at//B,B)]
                if fragmented:
                    shared_sections.extend([(tail_lba,B),(tail_lba+1,len(base_payload)-2*B)])
                else:
                    shared_sections.append((tail_lba,len(base_payload)-B))
                for view in ((False,True) if joliet else (False,)):
                    assert records(bridge,'COMMON/BASE.BIN',view)==shared_sections
                # Matching ISO and Joliet chains must not authorize an
                # inconsistent physical mapping with UDF.
                for sector in (at//B,at//B+2):
                    bad=bytearray(raw)
                    for field in shared_chain_fields:both(bad,field,sector)
                    bridge.write_bytes(bad)
                    for args in (
                        ('add','COMMON/BASE.BIN',replacement),
                        ('delete','COMMON/BASE.BIN'),
                        ('add','COMMON/NEW.BIN',replacement),
                        ('add','COMMON/PRIVATE.BIN',replacement)):
                        run(editor,bridge,*args,success=False)
                        assert bridge.read_bytes()==bad
                    assert not list(root.glob('.iso-wcx-edit-*'))
                bridge.write_bytes(raw)

            private_expected={'hello':b'world','keep':b'keep me',
                              'COMMON/PRIVATE.BIN':private.read_bytes(),'OTHER/':None}
            def verify(before,number,udf_only=False):
                after=bridge.read_bytes()
                assert len(after)>len(before)
                restored=bytearray(after[:len(before)])
                for vd in descriptors:
                    if udf_only:
                        assert after[vd*B:(vd+1)*B]==before[vd*B:(vd+1)*B]
                    else:
                        for offset,n in ((80,8),(132,58)):
                            pos=vd*B+offset
                            restored[pos:pos+n]=before[pos:pos+n]
                        assert struct.unpack_from('<I',after,vd*B+80)[0]==len(after)//B-(9 if gpt else 0)
                restored[458:462]=before[458:462]
                if gpt:
                    for offset,n in ((16,4),(32,8),(48,8)):
                        pos=512+offset
                        restored[pos:pos+n]=before[pos:pos+n]
                    retired=len(before)-33*512
                    assert not any(after[retired:len(before)])
                    restored[retired:]=before[retired:]
                    last=len(after)//512-1
                    entries=before[1024:1024+16384]
                    assert struct.unpack_from('<I',after,458)[0]==last
                    for here,other,table in ((1,last,2),(last,1,last-32)):
                        header=bytearray(after[here*512:(here+1)*512])
                        assert header[:8]==b'EFI PART'
                        assert struct.unpack_from('<QQQQ',header,24)==(here,other,34,last-33)
                        assert struct.unpack_from('<QIII',header,72)==(table,128,128,zlib.crc32(entries))
                        crc=struct.unpack_from('<I',header,16)[0]
                        p32(header,16,0)
                        assert crc==zlib.crc32(header[:92])
                        assert after[table*512:table*512+16384]==entries
                else:
                    restored[451:454]=before[451:454]
                    assert len(after)%(10*B)==0
                    sectors=len(after)//512
                    cylinder=min(sectors//40-1,1023)
                    assert struct.unpack_from('<I',after,458)[0]==sectors
                    assert after[451:454]==bytes((9,4|((cylinder>>2)&0xc0),cylinder&255))
                    assert struct.unpack_from('<H',after,len(after)-B)[0]==261
                    assert after[len(after)-B+27]==248
                    assert struct.unpack_from('<I',after,len(after)-B+12)[0]==len(after)//B-PARTITION-1
                assert restored==before
                assert read_image(bridge)=={**expected,**iso_expected}
                if joliet:assert read_image(bridge,True)=={**expected,**iso_expected}
                validate_path_tables(bridge)
                out=root/f'vat-partial-{envelope}-{joliet}-{external}-{iso_only}-{number}'
                check_disc(inspector,bridge,out)
                files={p.relative_to(out).as_posix():p.read_bytes() for p in out.rglob('*') if p.is_file()}
                dirs={p.relative_to(out).as_posix()+'/':None for p in out.rglob('*') if p.is_dir()}
                assert {**files,**dirs}=={**expected,**private_expected}
                return after

            initial=raw
            if fragmented:
                # Exercise three scopes while the original fragmented
                # file remains live. Keep the rest of the regression
                # matrix independent by restoring the original snapshot.
                old_expected=expected.copy()
                old_private=private_expected.copy()
                old_iso=iso_expected.copy()
                neighbor=root/'vat-fragment-neighbor.bin'
                neighbor.write_bytes(b'fragmented shared neighbor')
                run(editor,bridge,'batch','add','COMMON/FRAG.BIN',neighbor,
                    'add','COMMON/PRIVATE.BIN',neighbor,'add','ONLY/FRAG.BIN',neighbor)
                expected['COMMON/FRAG.BIN']=neighbor.read_bytes()
                private_expected['COMMON/PRIVATE.BIN']=neighbor.read_bytes()
                iso_expected['ONLY/FRAG.BIN']=neighbor.read_bytes()
                fragmented_after=verify(raw,31)
                neighbor.write_bytes(b'private follow-up')
                run(editor,bridge,'add','COMMON/PRIVATE.BIN',neighbor)
                private_expected['COMMON/PRIVATE.BIN']=neighbor.read_bytes()
                fragmented_after=verify(fragmented_after,32,udf_only=True)
                for view in ((False,True) if joliet else (False,)):
                    assert records(bridge,'COMMON/BASE.BIN',view)==shared_sections
                result=run(editor,bridge,'batchcancelstaged','delete','COMMON/BASE.BIN',
                           success=False)
                assert result.returncode==3 and bridge.read_bytes()==fragmented_after
                assert not list(root.glob('.iso-wcx-edit-*'))
                run(editor,bridge,'delete','COMMON/BASE.BIN')
                del expected['COMMON/BASE.BIN']
                verify(fragmented_after,33)
                expected=old_expected
                private_expected=old_private
                iso_expected=old_iso
                bridge.write_bytes(raw)
            if not gpt or iso_only:
                replacement.write_bytes(b'first partial shared replacement')
                run(editor,bridge,'add','COMMON/BASE.BIN',replacement)
                expected['COMMON/BASE.BIN']=replacement.read_bytes()
                initial=verify(initial,0)
                if iso_only:
                    for view in ((False,True) if joliet else (False,)):
                        section,=records(bridge,'COMMON/BASE.BIN',view)
                        assert section[1]==len(replacement.read_bytes())
            replacement.write_bytes(b'new mirrored data')
            run(editor,bridge,'batch','mkdir','COMMON/SUB',
                'add','COMMON/SUB/NEW.BIN',replacement,'add','COMMON/TOP.BIN',replacement)
            expected.update({'COMMON/SUB/':None,'COMMON/SUB/NEW.BIN':replacement.read_bytes(),
                             'COMMON/TOP.BIN':replacement.read_bytes()})
            first=verify(initial,1)
            replacement.write_bytes(b'next')
            run(editor,bridge,'add','COMMON/SUB/NEXT.BIN',replacement)
            expected['COMMON/SUB/NEXT.BIN']=replacement.read_bytes()
            second=verify(first,2)
            if iso_only:
                for args in (
                    ('batch','add','ISO_ROOT.BIN',replacement,'add','COMMON/BASE.BIN',replacement,
                     'add','ROOT.BIN',replacement),
                    ('batch','delete','ISO_ROOT.BIN','delete','COMMON/BASE.BIN','delete','MISSING'),
                    ('batch','delete','ONLY','delete','hello','delete','MISSING'),
                    ('add','ONLY/MISSING/NEW.BIN',replacement),
                    ('batch','add','COMMON/ISOSUB/KEEP.BIN',replacement,
                     'add','COMMON/BASE.BIN',replacement,'add','ROOT.BIN',replacement),
                    ('delete','COMMON/ISOSUB'),
                    ('batch','delete','COMMON/ISOSUB','add','COMMON/NEW.BIN',replacement)):
                    run(editor,bridge,*args,success=False)
                    assert bridge.read_bytes()==second
                # ISOSUB is a shared directory. Its ISO-only child
                # must remain, but another shared child can be added.
                run(editor,bridge,'add','COMMON/ISOSUB/NEW.BIN',replacement)
                expected['COMMON/ISOSUB/NEW.BIN']=replacement.read_bytes()
                second=verify(second,21)
                # Equal-size independent ISO payloads may be edited
                # without appending VAT or changing any descriptor,
                # path table, UDF payload or partition byte.
                iso_source=root/'vat-iso-private-source.bin'
                iso_source.write_bytes(b'ISO-EDIT')
                replacement.write_bytes(b'ROOT-EDIT')
                run(editor,bridge,'batch','add','ISO_ROOT.BIN',replacement,
                    'add','COMMON/ISOSUB/KEEP.BIN',iso_source,
                    'add','ONLY/KEEP.BIN',iso_source)
                patched=bytearray(second)
                patched[35*B:35*B+9]=replacement.read_bytes()
                patched[34*B:34*B+8]=iso_source.read_bytes()
                patched[38*B:38*B+8]=iso_source.read_bytes()
                assert bridge.read_bytes()==patched
                iso_expected.update({'ISO_ROOT.BIN':replacement.read_bytes(),
                    'COMMON/ISOSUB/KEEP.BIN':iso_source.read_bytes(),
                    'ONLY/KEEP.BIN':iso_source.read_bytes()})
                assert read_image(bridge)=={**expected,**iso_expected}
                if joliet:assert read_image(bridge,True)=={**expected,**iso_expected}
                validate_path_tables(bridge)
                out=root/f'vat-iso-patch-{envelope}-{joliet}-{external}'
                check_disc(inspector,bridge,out)
                files={p.relative_to(out).as_posix():p.read_bytes() for p in out.rglob('*') if p.is_file()}
                dirs={p.relative_to(out).as_posix()+'/':None for p in out.rglob('*') if p.is_dir()}
                assert {**files,**dirs}=={**expected,**private_expected}
                second=bytes(patched)

                replacement.write_bytes(b'CANCELLED')
                result=run(editor,bridge,'batchcancelstagedfixed','add','ISO_ROOT.BIN',
                           replacement,success=False)
                assert result.returncode==3 and bridge.read_bytes()==second
                assert not list(root.glob('.iso-wcx-edit-*'))
                # A payload containing a VRS signature at the sector
                # boundary must not become hidden UDF metadata.
                replacement.write_bytes(b'\0NSR03xyz')
                run(editor,bridge,'add','ISO_ROOT.BIN',replacement,success=False)
                assert bridge.read_bytes()==second
                replacement.write_bytes(b'ROOT-EDIT')
                run(editor,bridge,'batch','add','ISO_ROOT.BIN',replacement,
                    'add','COMMON/PRIVATE.BIN',replacement,
                    'delete','MISSING',success=False)
                assert bridge.read_bytes()==second
                assert not list(root.glob('.iso-wcx-edit-*'))
                replacement.write_bytes(b'next')
            for args in (
                ('add','ROOT.BIN',replacement),
                ('batch','add','COMMON/OK.BIN',replacement,'add','ROOT.BIN',replacement),
                ('batch','add','COMMON/OK.BIN',replacement,'add','COMMON/PRIVATE.BIN',replacement,
                 'delete','MISSING'),
                ('batch','mkdir','COMMON/PRIVATE.BIN','add','COMMON/PRIVATE.BIN/X',replacement)):
                run(editor,bridge,*args,success=False)
                assert bridge.read_bytes()==second
            result=run(editor,bridge,'batchcancelstaged','mkdir','COMMON/ABORT',
                       'add','COMMON/ABORT/NEW.BIN',replacement,success=False)
            assert result.returncode==3 and bridge.read_bytes()==second

            # Replacing a shared entry after the ISO tree has moved
            # beyond sector 256 must append a fresh directory tree.
            replacement.write_bytes(b'updated shared file'*500)
            run(editor,bridge,'add','COMMON/SUB/NEXT.BIN',replacement)
            expected['COMMON/SUB/NEXT.BIN']=replacement.read_bytes()
            third=verify(second,3)

            # Mixed operations: replace, recursively delete a shared
            # subtree, and create another shared subtree atomically.
            replacement.write_bytes(b'mixed batch payload')
            run(editor,bridge,'batch','delete','COMMON/SUB',
                'delete','COMMON/SUB/NEW.BIN','add','COMMON/BASE.BIN',replacement,
                'mkdir','COMMON/NEST','add','COMMON/NEST/FILE.BIN',replacement,
                'delete','COMMON/TOP.BIN')
            for key in list(expected):
                if key.startswith('COMMON/SUB/') or key=='COMMON/TOP.BIN':
                    del expected[key]
            expected.update({'COMMON/BASE.BIN':replacement.read_bytes(),
                             'COMMON/NEST/':None,
                             'COMMON/NEST/FILE.BIN':replacement.read_bytes()})
            fourth=verify(third,4)

            # COMMON is shared, but its PRIVATE.BIN is UDF-only. Its
            # recursive removal would destroy an unrelated namespace.
            for args in (
                ('delete','COMMON'),
                ('batch','delete','COMMON','add','COMMON/NEW.BIN',replacement),
                ('batch','delete','COMMON/NEST','add','COMMON/NEST/X.BIN',replacement),
                ('batch','delete','COMMON/NEST','delete','COMMON/NEST/MISSING'),
                ('batch','delete','COMMON/NEST','delete','common/nest'),
                ('batch','delete','COMMON/BASE.BIN','add','OTHER/NEW.BIN',replacement,
                 'delete','OTHER/MISSING')):
                run(editor,bridge,*args,success=False)
                assert bridge.read_bytes()==fourth
            result=run(editor,bridge,'batchcancelstaged','delete','COMMON/NEST',
                       'add','COMMON/BASE.BIN',replacement,success=False)
            assert result.returncode==3 and bridge.read_bytes()==fourth

            # A shared recursive delete followed by another append
            # preserves the independent file in its parent directory.
            run(editor,bridge,'delete','COMMON/NEST')
            del expected['COMMON/NEST/']
            del expected['COMMON/NEST/FILE.BIN']
            fifth=verify(fourth,5)
            run(editor,bridge,'add','COMMON/AGAIN.BIN',replacement)
            expected['COMMON/AGAIN.BIN']=replacement.read_bytes()
            sixth=verify(fifth,6)

            # UDF-only changes must not reauthor ISO descriptors or
            # path tables. Test both inline/external payloads, a private
            # path under a shared directory, and a new private subtree.
            replacement.write_bytes(b'private large content'*1000)
            run(editor,bridge,'add','COMMON/PRIVATE.BIN',replacement)
            private_expected['COMMON/PRIVATE.BIN']=replacement.read_bytes()
            seventh=verify(sixth,7,udf_only=True)
            replacement.write_bytes(b'')
            run(editor,bridge,'batch','add','COMMON/PRIVATE.BIN',replacement,
                'mkdir','OTHER/NEST','add','OTHER/NEST/ZERO.BIN',replacement,
                'delete','keep')
            private_expected['COMMON/PRIVATE.BIN']=b''
            private_expected['OTHER/NEST/']=None
            private_expected['OTHER/NEST/ZERO.BIN']=b''
            del private_expected['keep']
            eighth=verify(seventh,8,udf_only=True)
            replacement.write_bytes(b'next private payload')
            run(editor,bridge,'batch','add','OTHER/NEXT.BIN',replacement,
                'delete','OTHER/NEST','delete','OTHER/NEST/ZERO.BIN',
                'delete','COMMON/PRIVATE.BIN')
            del private_expected['OTHER/NEST/']
            del private_expected['OTHER/NEST/ZERO.BIN']
            del private_expected['COMMON/PRIVATE.BIN']
            private_expected['OTHER/NEXT.BIN']=replacement.read_bytes()
            ninth=verify(eighth,9,udf_only=True)
            for args in (
                ('add','ROOT.BIN',replacement),
                ('batch','add','OTHER/NEW.BIN',replacement,'add','COMMON/BASE.BIN',replacement,
                 'add','ROOT.BIN',replacement),
                ('batch','delete','OTHER','add','OTHER/NEW.BIN',replacement),
                ('batch','delete','OTHER','delete','OTHER/MISSING.BIN'),
                ('add','other/NEXT.BIN',replacement),
                ('delete','OTHER/next.bin')):
                run(editor,bridge,*args,success=False)
                assert bridge.read_bytes()==ninth
            result=run(editor,bridge,'batchcancelstaged','delete','OTHER',
                       'add','hello',replacement,success=False)
            assert result.returncode==3 and bridge.read_bytes()==ninth

            # Mixed ownership is resolved from the original tree, not
            # from the order in which the requests happen to arrive.
            # Preserve the byte-exact historical prefix and verify all
            # three namespaces with the usual independent readers.
            mixed_source=root/'vat-mixed-source.bin'
            mixed_source.write_bytes(b'mixed independent payload'*200)
            replacement.write_bytes(b'mixed shared payload')
            args=['batch','add','COMMON/MIX/NEW.BIN',replacement,
                  'mkdir','COMMON/MIX',
                  'add','OTHER/MIX/NEW.BIN',mixed_source,
                  'mkdir','OTHER/MIX']
            if iso_only:
                args+=['add','ONLY/MIX/NEW.BIN',mixed_source,
                       'mkdir','ONLY/MIX']
            run(editor,bridge,*args)
            expected.update({'COMMON/MIX/':None,
                             'COMMON/MIX/NEW.BIN':replacement.read_bytes()})
            private_expected.update({'OTHER/MIX/':None,
                                     'OTHER/MIX/NEW.BIN':mixed_source.read_bytes()})
            if iso_only:
                iso_expected.update({'ONLY/MIX/':None,
                                     'ONLY/MIX/NEW.BIN':mixed_source.read_bytes()})
            mixed=verify(ninth,27)
            trailer=10 if gpt else 1
            def predecessor(data):
                fe=len(data)-trailer*B
                assert struct.unpack_from('<H',data,fe)[0]==261
                size=struct.unpack_from('<Q',data,fe+56)[0]
                mode=struct.unpack_from('<H',data,fe+34)[0]
                if mode==3:table=fe+176
                else:
                    assert mode==0
                    table=(PARTITION+struct.unpack_from('<I',data,fe+180)[0])*B
                assert size>=152
                return struct.unpack_from('<I',data,table+132)[0]
            assert predecessor(mixed)==len(ninth)//B-trailer-PARTITION

            # Even in a mixed request, recursive deletion may not
            # consume private descendants of a shared directory.
            for args in (
                (('batch','delete','COMMON','add','OTHER/ABORT.BIN',replacement)
                 if iso_only else
                 ('batch','delete','COMMON','add','OTHER/ABORT.BIN',replacement,
                  'delete','MISSING')),
                ('batch','add','COMMON/MIX/ABORT.BIN',replacement,
                 'add','OTHER/MISSING/ABORT.BIN',mixed_source),
                ('batch','delete','COMMON/MIX','add','COMMON/MIX/ABORT.BIN',replacement,
                 'add','OTHER/ABORT.BIN',mixed_source),
                ('batch','add','COMMON/MIX/ABORT.BIN',replacement,
                 'add','other/MIX/NEW.BIN',mixed_source)):
                run(editor,bridge,*args,success=False)
                assert bridge.read_bytes()==mixed
            cancel_args=['batchcancelstaged','delete','COMMON/MIX',
                         'add','OTHER/MIX/NEW.BIN',replacement]
            if iso_only:cancel_args+=['delete','ONLY/MIX']
            result=run(editor,bridge,*cancel_args,success=False)
            assert result.returncode==3 and bridge.read_bytes()==mixed
            assert not list(root.glob('.iso-wcx-edit-*'))

            # Replace and recursively delete across all scopes in
            # one session. Explicit overlapping selections coalesce.
            args=['batch','delete','COMMON/MIX','delete','COMMON/MIX/NEW.BIN',
                  'delete','OTHER/MIX','delete','OTHER/MIX/NEW.BIN',
                  'add','COMMON/BASE.BIN',replacement,'add','hello',mixed_source]
            if iso_only:
                args+=['delete','ONLY/MIX','delete','ONLY/MIX/NEW.BIN',
                       'add','ISO_ROOT.BIN',mixed_source]
            run(editor,bridge,*args)
            del expected['COMMON/MIX/'],expected['COMMON/MIX/NEW.BIN']
            expected['COMMON/BASE.BIN']=replacement.read_bytes()
            del private_expected['OTHER/MIX/'],private_expected['OTHER/MIX/NEW.BIN']
            private_expected['hello']=mixed_source.read_bytes()
            if iso_only:
                del iso_expected['ONLY/MIX/'],iso_expected['ONLY/MIX/NEW.BIN']
                iso_expected['ISO_ROOT.BIN']=mixed_source.read_bytes()
            ninth=verify(mixed,28)
            assert predecessor(ninth)==len(mixed)//B-trailer-PARTITION
            if iso_only:
                # Mixed private-only batch: no shared request is
                # necessary when both independent scopes are proven.
                run(editor,bridge,'batch','add','ONLY/PAIR.BIN',replacement,
                    'add','OTHER/PAIR.BIN',mixed_source)
                iso_expected['ONLY/PAIR.BIN']=replacement.read_bytes()
                private_expected['OTHER/PAIR.BIN']=mixed_source.read_bytes()
                pair=verify(ninth,29)
                assert predecessor(pair)==len(ninth)//B-trailer-PARTITION
                # ISO-only plus shared, without private-UDF mutations.
                run(editor,bridge,'batch','delete','ONLY/PAIR.BIN',
                    'add','COMMON/BASE.BIN',mixed_source)
                del iso_expected['ONLY/PAIR.BIN']
                expected['COMMON/BASE.BIN']=mixed_source.read_bytes()
                ninth=verify(pair,30)
                assert predecessor(ninth)==len(pair)//B-trailer-PARTITION
            run(editor,bridge,'delete','OTHER')
            for key in list(private_expected):
                if key.startswith('OTHER/'):del private_expected[key]
            tenth=verify(ninth,10,udf_only=True)
            # A coordinated shared append after independent updates
            # must still observe the exact current UDF namespace.
            run(editor,bridge,'add','COMMON/LATER.BIN',replacement)
            expected['COMMON/LATER.BIN']=replacement.read_bytes()
            sixth=verify(tenth,11)
            if iso_only:
                # A distinct ISO name pointing into a live shared UDF
                # extent is not an independent file. Reject atomically.
                bad=bytearray(raw)
                for field in alias_fields:both(bad,field,at//B)
                bridge.write_bytes(bad)
                run(editor,bridge,'add','COMMON/NEW.BIN',replacement,success=False)
                assert bridge.read_bytes()==bad
                run(editor,bridge,'add','COMMON/PRIVATE.BIN',replacement,success=False)
                assert bridge.read_bytes()==bad
                replacement.write_bytes(b'ROOT-EDIT')
                run(editor,bridge,'add','ISO_ROOT.BIN',replacement,success=False)
                assert bridge.read_bytes()==bad
                # An ISO-only record cannot point into the anchor,
                # current or historical VAT, or an EFI partition.
                for sector in (26,256,at//B):
                    bad=bytearray(raw)
                    for field in alias_fields:both(bad,field,sector)
                    bridge.write_bytes(bad)
                    run(editor,bridge,'add','ISO_ROOT.BIN',replacement,success=False)
                    assert bridge.read_bytes()==bad
                # Damage the newest VAT rather than falling back to a
                # historical mapping that merely permits file listing.
                bad=bytearray(raw)
                bad[-(10 if gpt else 1)*B+4]^=1
                bridge.write_bytes(bad)
                run(editor,bridge,'add','ISO_ROOT.BIN',replacement,success=False)
                assert bridge.read_bytes()==bad
                if joliet:
                    bad=bytearray(raw)
                    both(bad,alias_fields[1],34)
                    bridge.write_bytes(bad)
                    run(editor,bridge,'add','ISO_ROOT.BIN',replacement,success=False)
                    assert bridge.read_bytes()==bad
                # Reject later-section UDF aliases, self-overlaps,
                # and a different section address in the Joliet view.
                for sector in ((at//B,tail_lba,39) if fragmented else (at//B,39)):
                    bad=bytearray(raw)
                    for field in chain_fields:both(bad,field,sector)
                    bridge.write_bytes(bad)
                    replacement.write_bytes(b'new independent payload')
                    run(editor,bridge,'add','ONLY/CHAIN.BIN',replacement,success=False)
                    assert bridge.read_bytes()==bad
                    run(editor,bridge,'delete','ONLY/CHAIN.BIN',success=False)
                    assert bridge.read_bytes()==bad
                if joliet:
                    bad=bytearray(raw)
                    both(bad,chain_fields[1],42)
                    bridge.write_bytes(bad)
                    run(editor,bridge,'delete','ONLY/CHAIN.BIN',success=False)
                    assert bridge.read_bytes()==bad
                # The ISO-only removal route must also reject a
                # different name for the live shared file extent.
                bad=bytearray(raw)
                for field in alias_fields:both(bad,field,at//B)
                bridge.write_bytes(bad)
                run(editor,bridge,'delete','ISO_ROOT.BIN',success=False)
                assert bridge.read_bytes()==bad
                bridge.write_bytes(sixth)
            if not gpt:
                for defect in ('chs','partition','length','efi-alias'):
                    bad=bytearray(raw)
                    if defect=='chs':bad[453]^=1
                    elif defect=='partition':bad[466]=0x83
                    elif defect=='length':p32(bad,458,len(bad)//512-1)
                    else:p32(bad,470,at//512)
                    bridge.write_bytes(bad)
                    run(editor,bridge,'add','COMMON/BASE.BIN',replacement,success=False)
                    assert bridge.read_bytes()==bad
                    assert not list(root.glob('.iso-wcx-edit-*'))
                bridge.write_bytes(sixth)
            if iso_only:
                def vat_mapping(data):
                    icb=len(data)//B-(10 if gpt else 1)
                    fe=data[icb*B:(icb+1)*B]
                    assert struct.unpack_from('<H',fe)[0]==261 and fe[27]==248
                    size=struct.unpack_from('<Q',fe,56)[0]
                    mode=struct.unpack_from('<H',fe,34)[0]
                    if mode==3:table=fe[176:176+size]
                    else:
                        assert mode==0
                        start=PARTITION+struct.unpack_from('<I',fe,180)[0]
                        table=data[start*B:start*B+size]
                    assert len(table)==size and len(table)>=152
                    return icb-PARTITION,table

                def verify_iso_remaster(before,number):
                    after=verify(before,number)
                    old_icb,old_table=vat_mapping(before)
                    new_icb,new_table=vat_mapping(after)
                    assert new_icb>old_icb
                    assert struct.unpack_from('<I',new_table,132)[0]==old_icb
                    # All mappings and logical volume contents stay
                    # identical: only the VAT predecessor changes.
                    assert new_table[:132]==old_table[:132]
                    assert new_table[136:]==old_table[136:]
                    return after

                # Independent ISO payloads are allocated in fresh
                # unmapped sectors. Growing, shrinking and equal-size
                # edits of an appended file must preserve the VAT map.
                replacement.write_bytes(b'ISO-ONLY-RESIZED-PAYLOAD!'*17000)
                iso_source.write_bytes(b'ISO-ONLY-SHORT')
                run(editor,bridge,'batch','add','ISO_ROOT.BIN',replacement,
                    'add','COMMON/ISOSUB/KEEP.BIN',iso_source)
                iso_expected['ISO_ROOT.BIN']=replacement.read_bytes()
                iso_expected['COMMON/ISOSUB/KEEP.BIN']=iso_source.read_bytes()
                resized=verify_iso_remaster(sixth,15)
                for data in (replacement.read_bytes(),iso_source.read_bytes()):
                    assert resized.find(data,len(sixth))>=len(sixth)
                replacement.write_bytes(b'shrunk')
                run(editor,bridge,'add','ISO_ROOT.BIN',replacement)
                iso_expected['ISO_ROOT.BIN']=replacement.read_bytes()
                shrunk=verify_iso_remaster(resized,16)
                replacement.write_bytes(b'newest')
                run(editor,bridge,'add','ISO_ROOT.BIN',replacement)
                iso_expected['ISO_ROOT.BIN']=replacement.read_bytes()
                sixth=verify_iso_remaster(shrunk,17)

                replacement.write_bytes(b'cancel resize'*400)
                result=run(editor,bridge,'batchcancelstaged','add','ISO_ROOT.BIN',
                           replacement,success=False)
                assert result.returncode==3 and bridge.read_bytes()==sixth
                for args in (
                    ('batch','add','ISO_ROOT.BIN',replacement,'add','hello',replacement,
                     'delete','MISSING'),
                    ('batch','add','ISO_ROOT.BIN',replacement,'add','COMMON/BASE.BIN',replacement,
                     'add','ROOT.BIN',replacement),
                    ('batch','delete','ONLY','add','ONLY/KEEP.BIN',replacement),
                    ('add','ONLY/MISSING/NEW.BIN',replacement)):
                    run(editor,bridge,*args,success=False)
                    assert bridge.read_bytes()==sixth
                replacement.write_bytes(b'')
                run(editor,bridge,'batch','add','ISO_ROOT.BIN',replacement,
                    'add','ONLY/ZERO.BIN',replacement)
                iso_expected['ISO_ROOT.BIN']=b''
                iso_expected['ONLY/ZERO.BIN']=b''
                sixth=verify_iso_remaster(sixth,22)
                # Repeat a zero-length replacement and then populate
                # the formerly empty record with real data.
                run(editor,bridge,'add','ISO_ROOT.BIN',replacement)
                sixth=verify_iso_remaster(sixth,23)
                replacement.write_bytes(b'formerly empty')
                run(editor,bridge,'add','ISO_ROOT.BIN',replacement)
                iso_expected['ISO_ROOT.BIN']=replacement.read_bytes()
                sixth=verify_iso_remaster(sixth,24)

                # Capacity, not the old 64 MiB buffer limit, bounds the
                # stream. This sparse source exceeds every fixture.
                with replacement.open('wb') as oversized:oversized.truncate((capacity+1)*B)
                run(editor,bridge,'add','ISO_ROOT.BIN',replacement,success=False)
                assert bridge.read_bytes()==sixth
                assert not list(root.glob('.iso-wcx-edit-*'))

                # Exercise both MBR and GPT with a >64 MiB payload.
                # Restore the small snapshot afterwards so subsequent
                # matrix cases need not repeatedly copy a large image.
                if large_case:
                    import hashlib
                    with replacement.open('wb') as large:
                        chunk=b'VAT ISO stream payload!'*4096
                        for _ in range(750):large.write(chunk)
                        large.write(b'tail')
                    assert replacement.stat().st_size>64*1024*1024
                    payload=replacement.read_bytes()
                    iso_expected['ONLY/LARGE.BIN']=payload
                    run(editor,bridge,'add','ONLY/LARGE.BIN',replacement)
                    grown=verify_iso_remaster(sixth,25)
                    assert grown.find(payload,len(sixth))>=len(sixth)
                    assert hashlib.sha256(read_image(bridge)['ONLY/LARGE.BIN']).digest()==hashlib.sha256(payload).digest()
                    del iso_expected['ONLY/LARGE.BIN'],grown,payload
                    bridge.write_bytes(sixth)
                    assert not list(root.glob('.iso-wcx-edit-*'))
                replacement.write_bytes(b'ISO-only new subtree payload'*700)
                iso_source.write_bytes(b'new short file')
                # Add nested files/directories only below a proven
                # independent ISO parent. Both orderings are valid:
                # the planner sorts explicitly created parents first.
                run(editor,bridge,'batch','add','ONLY/NEST/DEEP/NEW.BIN',replacement,
                    'mkdir','ONLY/NEST/DEEP','mkdir','ONLY/NEST',
                    'mkdir','ONLY/EMPTY','add','ONLY/NEW.BIN',iso_source)
                iso_expected.update({
                    'ONLY/NEST/':None,'ONLY/NEST/DEEP/':None,
                    'ONLY/NEST/DEEP/NEW.BIN':replacement.read_bytes(),
                    'ONLY/EMPTY/':None,'ONLY/NEW.BIN':iso_source.read_bytes()})
                created=verify_iso_remaster(sixth,18)
                # A newly created private subtree stays ISO-only in
                # the next transaction, even when other ISO files are
                # replaced or unlinked at the same time.
                replacement.write_bytes(b'ISO-only follow-up'*200)
                run(editor,bridge,'batch','delete','ONLY/EMPTY',
                    'add','ONLY/NEST/DEEP/NEW.BIN',iso_source,
                    'mkdir','ONLY/NEST/NEXT','add','ONLY/NEST/NEXT/LAST.BIN',replacement)
                del iso_expected['ONLY/EMPTY/']
                iso_expected.update({
                    'ONLY/NEST/DEEP/NEW.BIN':iso_source.read_bytes(),
                    'ONLY/NEST/NEXT/':None,
                    'ONLY/NEST/NEXT/LAST.BIN':replacement.read_bytes()})
                sixth=verify_iso_remaster(created,19)
                # Preserve original noncontiguous records through shared,
                # private-UDF and private-ISO transactions.
                for view in ((False,True) if joliet else (False,)):
                    assert records(bridge,'ONLY/CHAIN.BIN',view)==[(39,B),(41,7)]
                replacement.write_bytes(b'shrunk fragmented chain')
                run(editor,bridge,'add','ONLY/CHAIN.BIN',replacement)
                iso_expected['ONLY/CHAIN.BIN']=replacement.read_bytes()
                sixth=verify_iso_remaster(sixth,26)
                for view in ((False,True) if joliet else (False,)):
                    chain=records(bridge,'ONLY/CHAIN.BIN',view)
                    assert len(chain)==1 and chain[0][1]==len(replacement.read_bytes())
                for args in (
                    ('add','ROOT.BIN',replacement),
                    ('mkdir','ROOTDIR'),
                    ('add','ONLY/MISSING/NEW.BIN',replacement),
                    ('add','ONLY/KEEP.BIN/NEW.BIN',replacement),
                    ('batch','mkdir','ONLY/CASE','mkdir','only/case'),
                    ('batch','mkdir','ONLY/NEW.BIN','add','ONLY/NEW.BIN/X',replacement),
                    ('batch','delete','ONLY/NEST','add','ONLY/NEST/ABORT.BIN',replacement),
                    ('batch','add','ONLY/OTHER.BIN',replacement,
                     'add','COMMON/OTHER.BIN',replacement,'add','ROOT.BIN',replacement),
                    ('batch','add','ONLY/OTHER.BIN',replacement,
                     'add','hello',replacement,'delete','MISSING')):
                    run(editor,bridge,*args,success=False)
                    assert bridge.read_bytes()==sixth
                result=run(editor,bridge,'batchcancelstaged','mkdir','ONLY/CANCEL',
                           'add','ONLY/CANCEL/ABORT.BIN',replacement,success=False)
                assert result.returncode==3 and bridge.read_bytes()==sixth
                assert not list(root.glob('.iso-wcx-edit-*'))
                replacement.write_bytes(b'next')

                for args in (
                    ('batch','delete','ONLY','delete','ONLY/MISSING.BIN'),
                    ('batch','delete','ISO_ROOT.BIN','delete','iso_root.bin'),
                    ('batch','delete','ISO_ROOT.BIN','delete','COMMON/BASE.BIN','delete','MISSING'),
                    ('batch','delete','ISO_ROOT.BIN','delete','hello','delete','MISSING'),
                    ('delete','COMMON/ISOSUB')):
                    run(editor,bridge,*args,success=False)
                    assert bridge.read_bytes()==sixth
                result=run(editor,bridge,'batchcancelstaged','delete','ONLY',
                           'delete','ISO_ROOT.BIN',success=False)
                assert result.returncode==3 and bridge.read_bytes()==sixth
                assert not list(root.glob('.iso-wcx-edit-*'))

                # Coalesce overlapping explicit selections while
                # preserving every original UDF path and payload.
                run(editor,bridge,'batch','delete','ONLY','delete','ONLY/KEEP.BIN',
                    'delete','ISO_ROOT.BIN')
                for key in list(iso_expected):
                    if key.startswith('ONLY/') or key=='ISO_ROOT.BIN':
                        del iso_expected[key]
                removed=verify_iso_remaster(sixth,12)
                # An ISO-only child under a shared directory is also
                # removable without unlinking its shared siblings.
                run(editor,bridge,'delete','COMMON/ISOSUB/KEEP.BIN')
                del iso_expected['COMMON/ISOSUB/KEEP.BIN']
                removed=verify_iso_remaster(removed,13)
                run(editor,bridge,'delete','ISO_ROOT.BIN',success=False)
                assert bridge.read_bytes()==removed
                replacement.write_bytes(b'shared after ISO-only deletion')
                run(editor,bridge,'add','COMMON/ISOSUB/LAST.BIN',replacement)
                expected['COMMON/ISOSUB/LAST.BIN']=replacement.read_bytes()
                verify(removed,14)
            assert not list(root.glob('.iso-wcx-edit-*'))


def test_vat_mbr_bridge(editor,inspector,root,image,replacement):
    from test_iso_edit import fixture, both, read_image
    bridge=root/'vat-mbr.iso'
    def build(external,capacity=8192):
        raw=vat_append_image(capacity=capacity,external_table=external)
        optical=fixture(boot=True,boot_efi=True)
        raw[16*B:19*B]=optical[16*B:19*B]
        raw[20*B:22*B]=optical[20*B:22*B]
        raw[24*B:27*B]=optical[24*B:27*B]
        both(raw,16*B+80,len(raw)//B)
        p16(raw,24*B+38,4);p16(raw,24*B+102,4)
        # 10 heads * 4 sectors = 10 optical sectors per cylinder.
        # The clean initial fixture is exactly 550 optical sectors.
        raw[0:32]=bytes(range(32))
        raw[446:454]=bytes((0x80,0,1,0,0x17,9,4,54))
        p32(raw,454,0);p32(raw,458,len(raw)//512)
        raw[466]=0xef
        p32(raw,470,26*4);p32(raw,474,4)
        raw[510:512]=b'\x55\xaa'
        return raw
    for external in (False,True):
        initial=build(external)
        bridge.write_bytes(initial)
        iso_before=read_image(bridge)
        def verify(before,after):
            assert len(after)>len(before)
            assert len(after)%(10*B)==0
            restored=bytearray(after[:len(before)])
            restored[451:454]=before[451:454]
            restored[458:462]=before[458:462]
            assert restored==before
            sectors=len(after)//512
            assert struct.unpack_from('<I',after,458)[0]==sectors
            c=min(sectors//40-1,1023)
            assert after[451:454]==bytes((9,4|((c>>2)&0xc0),c&255))
            at=len(after)-B
            assert struct.unpack_from('<H',after,at)[0]==261
            assert after[at+27]==248
            assert struct.unpack_from('<I',after,at+12)[0]==len(after)//B-PARTITION-1
            size=struct.unpack_from('<Q',after,at+56)[0]
            if external:
                assert struct.unpack_from('<H',after,at+34)[0]==0
                length,lba=struct.unpack_from('<II',after,at+176)
                assert length==size
                table_at=(PARTITION+lba)*B
                assert table_at+((size+B-1)//B)*B==at
            else:
                assert struct.unpack_from('<H',after,at+34)[0]==3
                table_at=at+176
            assert struct.unpack_from('<I',after,table_at+132)[0]==len(before)//B-PARTITION-1
            assert read_image(bridge)==iso_before
        replacement.write_bytes(b'MBR data'*1000)
        run(editor,bridge,'batch','mkdir','TREE','add','TREE/FILE.BIN',replacement)
        first=bridge.read_bytes();verify(initial,first)
        out=root/f'vat-mbr-{external}-1'
        check_disc(inspector,bridge,out)
        assert (out/'TREE'/'FILE.BIN').read_bytes()==replacement.read_bytes()
        replacement.write_bytes(b'next')
        run(editor,bridge,'add','TREE/FILE.BIN',replacement)
        second=bridge.read_bytes();verify(first,second)
        out=root/f'vat-mbr-{external}-2'
        check_disc(inspector,bridge,out)
        assert (out/'TREE'/'FILE.BIN').read_bytes()==b'next'
        cancelled=run(editor,bridge,'batchcancelstaged','delete','TREE',success=False)
        assert cancelled.returncode==3
        assert bridge.read_bytes()==second
        run(editor,bridge,'delete','TREE')
        third=bridge.read_bytes();verify(second,third)
        out=root/f'vat-mbr-{external}-3'
        check_disc(inspector,bridge,out)
        assert sorted(p.name for p in out.iterdir())==['hello','keep']
        # An ISO-only name cannot become a UDF-only alias.
        run(editor,bridge,'add','HELLO.TXT',replacement,success=False)
        assert bridge.read_bytes()==third
        for defect in ('chs','partition','length','capacity'):
            bad=build(external,253 if defect=='capacity' else 8192)
            if defect=='chs':bad[453]^=1
            elif defect=='partition':bad[466]=0x83
            elif defect=='length':p32(bad,458,len(bad)//512-1)
            bridge.write_bytes(bad)
            run(editor,bridge,'add','hello',replacement,success=False)
            assert bridge.read_bytes()==bad
            assert not list(root.glob('.iso-wcx-edit-*'))


def test_vat_gpt_bridge(editor,inspector,root,image,replacement):
    from test_iso_edit import fixture, both, read_image
    import zlib
    bridge=root/'vat-gpt.iso'
    def build(external):
        raw=vat_append_image(capacity=8192,external_table=external)
        optical=fixture(boot=True,boot_efi=True)
        raw[16*B:19*B]=optical[16*B:19*B]
        raw[20*B:22*B]=optical[20*B:22*B]
        raw[24*B:27*B]=optical[24*B:27*B]
        both(raw,16*B+80,len(raw)//B)
        p16(raw,24*B+38,4);p16(raw,24*B+102,4)
        vat_gpt_envelope(raw)
        return raw
    for external in (False,True):
        initial=build(external)
        bridge.write_bytes(initial)
        iso_before=read_image(bridge)
        entries=initial[1024:1024+16384]
        def verify(before,after):
            assert len(after)>len(before)
            assert after[1024:len(before)-33*512]==before[1024:len(before)-33*512]
            assert not any(after[len(before)-33*512:len(before)])
            restored=bytearray(after[:1024])
            restored[458:462]=before[458:462]
            for at,n in ((16,4),(32,8),(48,8)):
                restored[512+at:512+at+n]=before[512+at:512+at+n]
            assert restored==before[:1024]
            last=len(after)//512-1
            assert struct.unpack_from('<I',after,458)[0]==last
            for here,other,table in ((1,last,2),(last,1,last-32)):
                h=bytearray(after[here*512:(here+1)*512])
                assert h[:8]==b'EFI PART'
                assert struct.unpack_from('<QQQQ',h,24)==(here,other,34,last-33)
                assert struct.unpack_from('<QIII',h,72)==(table,128,128,zlib.crc32(entries))
                crc=struct.unpack_from('<I',h,16)[0]
                p32(h,16,0)
                assert zlib.crc32(h[:92])==crc
                assert after[table*512:table*512+16384]==entries
            fe=len(after)-10*B
            assert not any(after[fe+B:len(after)-33*512])
            assert after[fe+27]==248
            assert struct.unpack_from('<I',after,fe+12)[0]==fe//B-PARTITION
            size=struct.unpack_from('<Q',after,fe+56)[0]
            if external:
                n,lba=struct.unpack_from('<II',after,fe+176)
                assert n==size and struct.unpack_from('<H',after,fe+34)[0]==0
                at=(PARTITION+lba)*B
                assert at+((n+B-1)//B)*B==fe
            else:
                assert struct.unpack_from('<H',after,fe+34)[0]==3
                at=fe+176
            assert struct.unpack_from('<I',after,at+132)[0]==len(before)//B-10-PARTITION
            assert read_image(bridge)==iso_before
        replacement.write_bytes(b'GPT payload'*1000)
        run(editor,bridge,'batch','mkdir','TREE','add','TREE/FILE.BIN',replacement)
        first=bridge.read_bytes()
        verify(initial,first)
        out=root/f'vat-gpt-{external}-1'
        check_disc(inspector,bridge,out)
        assert (out/'TREE'/'FILE.BIN').read_bytes()==replacement.read_bytes()
        replacement.write_bytes(b'new')
        run(editor,bridge,'add','TREE/FILE.BIN',replacement)
        second=bridge.read_bytes()
        verify(first,second)
        out=root/f'vat-gpt-{external}-2'
        check_disc(inspector,bridge,out)
        assert (out/'TREE'/'FILE.BIN').read_bytes()==b'new'
        cancelled=run(editor,bridge,'batchcancelstaged','delete','TREE',success=False)
        assert cancelled.returncode==3 and bridge.read_bytes()==second
        run(editor,bridge,'delete','TREE')
        third=bridge.read_bytes()
        verify(second,third)
        out=root/f'vat-gpt-{external}-3'
        check_disc(inspector,bridge,out)
        assert sorted(p.name for p in out.iterdir())==['hello','keep']
        # The writer must not recover a damaged latest VAT or guess
        # where the GPT trailer starts; an ISO-only target is protected.
        run(editor,bridge,'add','HELLO.TXT',replacement,success=False)
        assert bridge.read_bytes()==third
        for defect in ('crc','gap','vat'):
            bad=bytearray(initial)
            if defect=='crc':bad[-512+16]^=1
            elif defect=='gap':bad[-9*B]=1
            else:bad[-10*B+4]^=1
            bridge.write_bytes(bad)
            run(editor,bridge,'add','hello',replacement,success=False)
            assert bridge.read_bytes()==bad
        assert not list(root.glob('.iso-wcx-edit-*'))


def test_sparable_identity_writer(editor,inspector,root,image,replacement):
    """Single sparable map, real redirects, external immutable spare pool."""
    from test_udf_allocator import bitmap_image, update_tag, INTEGRITY_LBA
    for table_allocator in (False,True):
        raw=bytearray(bitmap_image())
        # Defective packet 16..31 maps to an external spare packet.
        # A second unused spare is also protected, and both table
        # copies must describe the same generation and entries.
        lvd=261*B
        pd=260*B
        bm=306*B
        lvid=INTEGRITY_LBA*B
        p32(raw,lvd+264,64);p32(raw,lvd+268,1)
        raw[lvd+440:lvd+504]=bytes(64)
        raw[lvd+440:lvd+442]=bytes((2,64))
        raw[lvd+445:lvd+468]=b'*UDF Sparable Partition'
        p16(raw,lvd+476,1);p16(raw,lvd+478,0)
        p16(raw,lvd+480,16);raw[lvd+482]=2
        p32(raw,lvd+484,B);p32(raw,lvd+488,280);p32(raw,lvd+492,281)
        update_tag(raw,lvd,504,261)
        for loc in (280,281):
            at=loc*B
            raw[at:at+B]=bytes(B)
            p16(raw,at,0);p16(raw,at+2,2)
            raw[at+17:at+35]=b'*UDF Sparing Table'
            p16(raw,at+48,2);p32(raw,at+52,7)
            p32(raw,at+56,16);p32(raw,at+60,560)
            p32(raw,at+64,0xffffffff);p32(raw,at+68,576)
            update_tag(raw,at,72,loc)
        raw[316*B:332*B]=b'D'*(16*B)
        raw[560*B:576*B]=b'R'*(16*B)
        raw[576*B:592*B]=b'S'*(16*B)
        def set_free(data,spans):
            available={i for first,count in spans for i in range(first,first+count)}
            data[bm:bm+B]=bytes(B)
            if table_allocator:
                p32(data,pd+56,B);p32(data,pd+60,6)
                p32(data,pd+64,0);p32(data,pd+68,0)
                p16(data,bm,263);p16(data,bm+2,2);data[bm+27]=1
                p32(data,bm+36,len(spans)*8)
                for i,(first,count) in enumerate(spans):
                    p32(data,bm+40+8*i,0x40000000|count*B)
                    p32(data,bm+44+8*i,first)
                update_tag(data,bm,40+8*len(spans),6)
            else:
                p16(data,bm,264);p16(data,bm+2,2)
                p32(data,bm+16,250);p32(data,bm+20,32)
                for logical in available:data[bm+24+logical//8]|=1<<(logical%8)
                update_tag(data,bm,56,6)
            p32(data,lvid+80,len(available));update_tag(data,lvid,88,INTEGRITY_LBA)
            update_tag(data,pd,512,260)
            return available
        original_free=set_free(raw,[(16,24),(48,8),(64,8)])
        # A canonical table merges the adjacent 16/32 ranges;
        # allocation must nevertheless exclude the first bad packet.
        protected=[(280,2),(316,16),(560,32)]
        def check_protected(data):
            assert len(data)==len(raw)
            for start,count in protected:
                assert data[start*B:(start+count)*B]==raw[start*B:(start+count)*B]
        payload=b''.join(bytes([i+1])*B for i in range(11))+b'FINAL'
        replacement.write_bytes(payload)
        image.write_bytes(raw)
        result=run(editor,image,'batchcancelstagedfixed','add','SPLIT.BIN',
                   replacement,success=False)
        assert result.returncode==3,(result.stdout,result.stderr)
        assert image.read_bytes()==raw
        run(editor,image,'add','SPLIT.BIN',replacement)
        after=image.read_bytes();check_protected(after)
        # Find the independent FID and verify its FE ShortADs never
        # point at redirected logical packets, despite their free bits.
        root_fe=301*B
        n=struct.unpack_from('<I',after,root_fe+172)[0]
        pos=root_fe+176
        child_lba=None
        while pos<root_fe+176+n:
            label_len=after[pos+19]
            impl=struct.unpack_from('<H',after,pos+36)[0]
            if after[pos+38+impl:pos+38+impl+label_len]==bytes([8])+b'SPLIT.BIN':
                child_lba=struct.unpack_from('<I',after,pos+24)[0]
            pos+=(38+impl+label_len+3)&~3
        assert child_lba is not None and child_lba not in range(16,32)
        child=(PARTITION+child_lba)*B
        ad_bytes=struct.unpack_from('<I',after,child+172)[0]
        assert ad_bytes>=16
        for at in range(child+176,child+176+ad_bytes,8):
            length,logical=struct.unpack_from('<II',after,at)
            assert not set(range(logical,logical+(length+B-1)//B))&set(range(16,32))
        out=root/f'sparable-safe-{table_allocator}'
        run(inspector,image,'--extract',out)
        assert (out/'SPLIT.BIN').read_bytes()==payload
        assert (out/'hello').read_bytes()==b'world'
        run(editor,image,'delete','SPLIT.BIN')
        after_delete=image.read_bytes();check_protected(after_delete)
        assert struct.unpack_from('<I',after_delete,lvid+80)[0]==len(original_free)
        run(editor,image,'mkdir','DATA')
        replacement.write_bytes(b'packet safe')
        run(editor,image,'add','DATA/NEW.BIN',replacement)
        out=root/f'sparable-dir-{table_allocator}'
        run(inspector,image,'--extract',out)
        assert (out/'DATA'/'NEW.BIN').read_bytes()==b'packet safe'
        check_protected(image.read_bytes())
        run(editor,image,'delete','DATA/NEW.BIN')
        run(editor,image,'delete','DATA')
        replacement.write_bytes(b'HELLO')
        run(editor,image,'add','hello',replacement)
        out=root/f'sparable-replace-{table_allocator}'
        run(inspector,image,'--extract',out)
        assert (out/'hello').read_bytes()==b'HELLO'
        check_protected(image.read_bytes())
        # An existing directory FE may itself be mapped; alternatively
        # only its external FID stream may occupy the active spare.
        # Construct both independently, with logical rather than physical
        # descriptor locations and full CRC coverage.
        for embedded_root in (True,False):
            directory=bytearray(raw)
            root_fe=301*B
            root_data=fid(302,'hello')
            update_tag(root_data,0,len(root_data),16)
            if embedded_root:
                globals()['fe'](directory,560,root_data,directory=True)
                update_tag(directory,560*B,176+len(root_data),16)
                p32(directory,300*B+404,16)
                update_tag(directory,300*B,512,0)
            else:
                globals()['fe'](directory,301,b'',directory=True)
                p16(directory,root_fe+34,0)
                p64(directory,root_fe+56,len(root_data))
                p64(directory,root_fe+64,1)
                p32(directory,root_fe+172,8)
                p32(directory,root_fe+176,len(root_data))
                p32(directory,root_fe+180,16)
                update_tag(directory,root_fe,184,1)
                directory[560*B:561*B]=root_data+bytes(B-len(root_data))
            initial_dir=set_free(directory,[(17,23),(48,8),(64,8)])
            image.write_bytes(directory)
            out=root/f'sparable-dir-before-{table_allocator}-{embedded_root}'
            run(inspector,image,'--extract',out)
            assert (out/'hello').read_bytes()==b'world'
            replacement.write_bytes(b'DIRECTORY PAYLOAD')
            result=run(editor,image,'batchcancelstagedfixed','mkdir','MAPPED',
                       'add','MAPPED/NEW.BIN',replacement,success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert image.read_bytes()==directory
            run(editor,image,'batch','mkdir','MAPPED',
                'add','MAPPED/NEW.BIN',replacement)
            changed=image.read_bytes()
            assert changed[316*B:332*B]==directory[316*B:332*B]
            assert changed[280*B:282*B]==directory[280*B:282*B]
            assert changed[561*B:592*B]==directory[561*B:592*B]
            assert struct.unpack_from('<I',changed,lvid+80)[0]==len(initial_dir)-2
            out=root/f'sparable-dir-edited-{table_allocator}-{embedded_root}'
            run(inspector,image,'--extract',out)
            assert (out/'MAPPED'/'NEW.BIN').read_bytes()==replacement.read_bytes()
            assert (out/'hello').read_bytes()==b'world'
            run(editor,image,'delete','MAPPED/NEW.BIN')
            run(editor,image,'delete','MAPPED')
            cleared=image.read_bytes()
            assert struct.unpack_from('<I',cleared,lvid+80)[0]==len(initial_dir)
            assert cleared[561*B:592*B]==directory[561*B:592*B]
            # Force a relocation into ordinary free sectors. The mapped
            # embedded FE remains live, while mapped external payload
            # is reclaimed and scrubbed. Batch allocation precedes release.
            image.write_bytes(directory)
            args=[]
            names=[f'N{i:02d}-'+'x'*69 for i in range(19)]
            for name in names:args.extend(('add',name,replacement))
            run(editor,image,'batch',*args)
            expanded=image.read_bytes()
            at=560*B if embedded_root else root_fe
            assert struct.unpack_from('<H',expanded,at+34)[0]&7==0
            logical=struct.unpack_from('<I',expanded,at+180)[0]
            assert not 16<=logical<32
            assert expanded[316*B:332*B]==directory[316*B:332*B]
            assert expanded[561*B:592*B]==directory[561*B:592*B]
            if not embedded_root:
                assert expanded[560*B:561*B]==bytes(B)
            out=root/f'sparable-dir-expanded-{table_allocator}-{embedded_root}'
            run(inspector,image,'--extract',out)
            assert (out/'hello').read_bytes()==b'world'
            assert all((out/name).read_bytes()==replacement.read_bytes() for name in names)
        # Fail closed when the only available active spare block is
        # insufficient for a new external file's FE plus payload.
        no_safe=bytearray(raw);set_free(no_safe,[(16,1)])
        # Valid remapped live object: replacement and reclamation
        # must address its active physical spare, not its defective
        # nominal sector.
        live=bytearray(raw)
        live[560*B:560*B+5]=b'world'
        fe=302*B
        p16(live,fe+34,0);p32(live,fe+172,8)
        p32(live,fe+176,5);p32(live,fe+180,16)
        p64(live,fe+64,1);update_tag(live,fe,184,2)
        set_free(live,[(17,23),(48,8),(64,8)])
        image.write_bytes(live)
        out=root/f'sparable-live-redirect-{table_allocator}'
        run(inspector,image,'--extract',out)
        assert (out/'hello').read_bytes()==b'world'
        replacement.write_bytes(b'REMAPPED SHORTAD')
        result=run(editor,image,'batchcancelstagedfixed','add','hello',
                   replacement,success=False)
        assert result.returncode==3,(result.stdout,result.stderr)
        assert image.read_bytes()==live
        run(editor,image,'add','hello',replacement)
        mapped=image.read_bytes()
        assert len(mapped)==len(live)
        assert mapped[560*B:560*B+replacement.stat().st_size]==replacement.read_bytes()
        assert mapped[560*B+replacement.stat().st_size:592*B]==live[560*B+replacement.stat().st_size:592*B]
        assert mapped[316*B:332*B]==live[316*B:332*B]
        assert mapped[280*B:282*B]==live[280*B:282*B]
        assert mapped[bm:bm+B]==live[bm:bm+B]
        assert mapped[lvid:lvid+B]==live[lvid:lvid+B]
        assert struct.unpack_from('<I',mapped,fe+180)[0]==16
        assert struct.unpack_from('<I',mapped,fe+176)[0]==replacement.stat().st_size
        out=root/f'sparable-remapped-data-replaced-{table_allocator}'
        run(inspector,image,'--extract',out)
        assert (out/'hello').read_bytes()==replacement.read_bytes()
        # Force growth to relocate into the same active spare packet,
        # while the old logical block remains allocated until planning
        # finishes. No identity run can hold this new payload.
        grow=bytearray(mapped)
        initial_grow=set_free(grow,[(17,15),(40,1)])
        body=b'G'*(3*B)+b'FINAL'
        replacement.write_bytes(body)
        image.write_bytes(grow)
        result=run(editor,image,'batchcancelstagedfixed','add','hello',
                   replacement,success=False)
        assert result.returncode==3,(result.stdout,result.stderr)
        assert image.read_bytes()==grow
        run(editor,image,'add','hello',replacement)
        grown=image.read_bytes()
        count=(len(body)+B-1)//B
        assert len(grown)==len(grow)
        assert grown[560*B:561*B]==bytes(B)
        assert grown[561*B:561*B+len(body)]==body
        assert grown[561*B+len(body):(561+count)*B]==bytes(count*B-len(body))
        assert grown[(561+count)*B:592*B]==grow[(561+count)*B:592*B]
        assert grown[316*B:332*B]==grow[316*B:332*B]
        assert grown[280*B:282*B]==grow[280*B:282*B]
        assert grown[301*B:302*B]==grow[301*B:302*B]
        assert grown[fe+160:fe+168]==grow[fe+160:fe+168]
        assert struct.unpack_from('<II',grown,fe+176)==(len(body),17)
        assert struct.unpack_from('<Q',grown,fe+64)[0]==count
        assert struct.unpack_from('<I',grown,lvid+80)[0]==len(initial_grow)-count+1
        out=root/f'sparable-grow-mapped-data-{table_allocator}'
        run(inspector,image,'--extract',out)
        assert (out/'hello').read_bytes()==body
        replacement.write_bytes(b'Z'*(50*B))
        run(editor,image,'add','hello',replacement,success=False)
        assert image.read_bytes()==grown
        # Reuse the released old block after the committed relocation.
        run(editor,image,'delete','hello')
        freed_growth=image.read_bytes()
        assert freed_growth[560*B:(561+count)*B]==bytes((count+1)*B)
        assert struct.unpack_from('<I',freed_growth,lvid+80)[0]==len(initial_grow)+2
        assert freed_growth[(561+count)*B:592*B]==grow[(561+count)*B:592*B]

        image.write_bytes(mapped)
        replacement.write_bytes(b'REMAPPED MIXED')
        run(editor,image,'batch','add','hello',replacement,
            'mkdir','DATA','add','DATA/NEW.BIN',replacement)
        mixed=image.read_bytes()
        assert mixed[560*B:560*B+replacement.stat().st_size]==replacement.read_bytes()
        assert mixed[560*B+replacement.stat().st_size:592*B]==mapped[560*B+replacement.stat().st_size:592*B]
        out=root/f'sparable-mapped-mixed-{table_allocator}'
        run(inspector,image,'--extract',out)
        assert (out/'hello').read_bytes()==replacement.read_bytes()
        assert (out/'DATA'/'NEW.BIN').read_bytes()==replacement.read_bytes()
        result=run(editor,image,'batchcancelstagedfixed','delete','hello',success=False)
        assert result.returncode==3,(result.stdout,result.stderr)
        assert image.read_bytes()==mixed
        run(editor,image,'delete','hello')
        removed=image.read_bytes()
        assert removed[560*B:561*B]==bytes(B)
        assert removed[561*B:592*B]==mixed[561*B:592*B]
        assert removed[316*B:332*B]==mixed[316*B:332*B]
        assert removed[280*B:282*B]==mixed[280*B:282*B]
        assert struct.unpack_from('<I',removed,lvid+80)[0]==struct.unpack_from('<I',mixed,lvid+80)[0]+2
        out=root/f'sparable-mapped-data-deleted-{table_allocator}'
        run(inspector,image,'--extract',out)
        assert not (out/'hello').exists()
        assert (out/'DATA'/'NEW.BIN').read_bytes()==replacement.read_bytes()

        # Embedded file FE itself can be redirected: original logical
        # tag location and all sibling sectors must remain unchanged.
        embedded=bytearray(raw)
        embedded[561*B:562*B]=raw[302*B:303*B]
        update_tag(embedded,561*B,181,17)
        root_fid=301*B+176
        p32(embedded,root_fid+24,17)
        update_tag(embedded,root_fid,44,1)
        update_tag(embedded,301*B,220,1)
        set_free(embedded,[(16,1),(18,22),(48,8),(64,8)])
        image.write_bytes(embedded)
        replacement.write_bytes(b'REMAPPED EMBEDDED FE')
        run(editor,image,'add','hello',replacement)
        embedded_after=image.read_bytes()
        assert embedded_after[561*B+176:561*B+176+replacement.stat().st_size]==replacement.read_bytes()
        assert struct.unpack_from('<I',embedded_after,561*B+12)[0]==17
        assert embedded_after[560*B:561*B]==embedded[560*B:561*B]
        assert embedded_after[562*B:592*B]==embedded[562*B:592*B]
        assert embedded_after[302*B:303*B]==embedded[302*B:303*B]
        assert embedded_after[316*B:332*B]==embedded[316*B:332*B]
        assert embedded_after[bm:bm+B]==embedded[bm:bm+B]
        out=root/f'sparable-remapped-fe-replaced-{table_allocator}'
        run(inspector,image,'--extract',out)
        assert (out/'hello').read_bytes()==replacement.read_bytes()

        # Grow a redirected embedded FE to external mapped data. Its
        # logical ICB remains 17, and its new ShortAD starts at 18,
        # never overlapping the retained FE in physical sector 561.
        embedded_grow=bytearray(embedded_after)
        initial_embedded=set_free(embedded_grow,[(16,1),(18,14),(40,1)])
        image.write_bytes(embedded_grow)
        body=b'H'*(4*B)+b'END'
        replacement.write_bytes(body)
        # A new directory and file join the same atomic growth batch.
        run(editor,image,'batch','add','hello',replacement,
            'mkdir','EXTRA')
        embedded_grown=image.read_bytes()
        count=(len(body)+B-1)//B
        assert struct.unpack_from('<H',embedded_grown,561*B+34)[0]&7==0
        assert struct.unpack_from('<I',embedded_grown,561*B+12)[0]==17
        assert struct.unpack_from('<II',embedded_grown,561*B+176)==(len(body),18)
        assert embedded_grown[561*B+160:561*B+168]==embedded_grow[561*B+160:561*B+168]
        assert embedded_grown[562*B:562*B+len(body)]==body
        assert embedded_grown[562*B+len(body):(562+count)*B]==bytes(count*B-len(body))
        assert embedded_grown[560*B:561*B]==embedded_grow[560*B:561*B]
        assert embedded_grown[(562+count)*B:592*B]==embedded_grow[(562+count)*B:592*B]
        assert embedded_grown[316*B:332*B]==embedded_grow[316*B:332*B]
        assert embedded_grown[280*B:282*B]==embedded_grow[280*B:282*B]
        assert embedded_grown[302*B:303*B]==embedded_grow[302*B:303*B]
        assert struct.unpack_from('<I',embedded_grown,lvid+80)[0]==len(initial_embedded)-count-1
        out=root/f'sparable-grow-mapped-fe-{table_allocator}'
        run(inspector,image,'--extract',out)
        assert (out/'hello').read_bytes()==body and (out/'EXTRA').is_dir()
        run(editor,image,'batch','delete','hello','delete','EXTRA')
        freed_embedded=image.read_bytes()
        assert freed_embedded[561*B:(562+count)*B]==bytes((count+1)*B)
        assert freed_embedded[560*B:561*B]==embedded_grow[560*B:561*B]
        assert freed_embedded[(562+count)*B:592*B]==embedded_grow[(562+count)*B:592*B]
        assert struct.unpack_from('<I',freed_embedded,lvid+80)[0]==len(initial_embedded)+1

        image.write_bytes(embedded_after)
        # Delete a redirected embedded FE by its logical ICB address.
        # The original physical FE and neighboring spare bytes are inert.
        run(editor,image,'delete','hello')
        removed_fe=image.read_bytes()
        assert removed_fe[561*B:562*B]==bytes(B)
        assert removed_fe[560*B:561*B]==embedded_after[560*B:561*B]
        assert removed_fe[562*B:592*B]==embedded_after[562*B:592*B]
        assert removed_fe[302*B:303*B]==embedded_after[302*B:303*B]
        assert removed_fe[316*B:332*B]==embedded_after[316*B:332*B]
        assert struct.unpack_from('<I',removed_fe,lvid+80)[0]==struct.unpack_from('<I',embedded_after,lvid+80)[0]+1
        out=root/f'sparable-mapped-fe-deleted-{table_allocator}'
        run(inspector,image,'--extract',out)
        assert not (out/'hello').exists()

        # A regular new FE can fit in ordinary blocks, but the payload
        # cannot. Reuse a live active spare packet via the logical map.
        fallback=bytearray(raw)
        initial=set_free(fallback,[(16,16),(40,2)])
        image.write_bytes(fallback)
        body=b'MAPPED PAYLOAD'*700
        replacement.write_bytes(body)
        result=run(editor,image,'batchcancelstagedfixed','add','REUSE.BIN',
                   replacement,success=False)
        assert result.returncode==3,(result.stdout,result.stderr)
        assert image.read_bytes()==fallback
        run(editor,image,'add','REUSE.BIN',replacement)
        reused=image.read_bytes()
        count=(len(body)+B-1)//B
        assert reused[560*B:560*B+len(body)]==body
        assert reused[560*B+len(body):(560+count)*B]==bytes(count*B-len(body))
        assert reused[(560+count)*B:592*B]==fallback[(560+count)*B:592*B]
        assert reused[316*B:332*B]==fallback[316*B:332*B]
        assert reused[280*B:282*B]==fallback[280*B:282*B]
        assert struct.unpack_from('<I',reused,lvid+80)[0]==len(initial)-count-1
        # The new FE lives at a nonredirected sector; its ShortAD
        # records the logical packet address, not physical sector 560.
        child=(PARTITION+40)*B
        assert struct.unpack_from('<H',reused,child)[0]==261
        assert struct.unpack_from('<II',reused,child+176)==(len(body),16)
        out=root/f'sparable-fallback-created-{table_allocator}'
        run(inspector,image,'--extract',out)
        assert (out/'REUSE.BIN').read_bytes()==body
        assert (out/'hello').read_bytes()==b'world'
        run(editor,image,'delete','REUSE.BIN')
        freed=image.read_bytes()
        assert freed[560*B:(560+count)*B]==bytes(count*B)
        assert freed[(560+count)*B:592*B]==fallback[(560+count)*B:592*B]
        assert struct.unpack_from('<I',freed,lvid+80)[0]==len(initial)
        run(editor,image,'add','AGAIN.BIN',replacement)
        out=root/f'sparable-fallback-reused-{table_allocator}'
        run(inspector,image,'--extract',out)
        assert (out/'AGAIN.BIN').read_bytes()==body
        assert image.read_bytes()[316*B:332*B]==fallback[316*B:332*B]

        # No identity blocks are free. New FEs, directory FID streams
        # and file payloads must use the already active replacement map.
        only_spare=bytearray(raw)
        initial=set_free(only_spare,[(16,16)])
        image.write_bytes(only_spare)
        replacement.write_bytes(b'MAPPED FE AND DIRECTORY')
        result=run(editor,image,'batchcancelstagedfixed','mkdir','FOLDER',
                   'add','FOLDER/NEW.BIN',replacement,success=False)
        assert result.returncode==3,(result.stdout,result.stderr)
        assert image.read_bytes()==only_spare
        run(editor,image,'batch','mkdir','FOLDER','add','FOLDER/NEW.BIN',replacement)
        active=image.read_bytes()
        dir_at=560*B;file_at=561*B
        assert struct.unpack_from('<H',active,dir_at)[0]==261
        assert active[dir_at+27]==4
        assert struct.unpack_from('<I',active,dir_at+12)[0]==16
        assert struct.unpack_from('<I',active,dir_at+176+12)[0]==16
        assert struct.unpack_from('<I',active,dir_at+176+24)[0]==17
        assert struct.unpack_from('<I',active,file_at+12)[0]==17
        assert active[file_at+27]==5
        assert active[file_at+176:file_at+176+replacement.stat().st_size]==replacement.read_bytes()
        assert active[562*B:592*B]==only_spare[562*B:592*B]
        assert struct.unpack_from('<I',active,lvid+80)[0]==len(initial)-2
        out=root/f'mapped-new-{table_allocator}'
        run(inspector,image,'--extract',out)
        assert (out/'FOLDER'/'NEW.BIN').read_bytes()==replacement.read_bytes()
        run(editor,image,'delete','FOLDER/NEW.BIN')
        run(editor,image,'delete','FOLDER')
        cleared=image.read_bytes()
        assert cleared[560*B:562*B]==bytes(2*B)
        assert cleared[562*B:592*B]==only_spare[562*B:592*B]
        assert struct.unpack_from('<I',cleared,lvid+80)[0]==len(initial)

        # Force the new mapped directory to spill its FID stream out
        # of the embedded FE. Fourteen 144-byte FIDs need one sector.
        image.write_bytes(only_spare)
        names=[f'N{i:02d}-'+'x'*99 for i in range(14)]
        args=['mkdir','DATA']
        for name in names:args.extend(('add','DATA/'+name,replacement))
        run(editor,image,'batch',*args)
        full=image.read_bytes()
        assert struct.unpack_from('<H',full,dir_at+34)[0]&7==0
        assert struct.unpack_from('<II',full,dir_at+176)==(2016,31)
        assert struct.unpack_from('<Q',full,dir_at+64)[0]==1
        assert struct.unpack_from('<I',full,lvid+80)[0]==0
        assert full[316*B:332*B]==only_spare[316*B:332*B]
        assert full[280*B:282*B]==only_spare[280*B:282*B]
        assert full[576*B:592*B]==only_spare[576*B:592*B]
        for offset in range(0,2016,144):
            assert struct.unpack_from('<I',full,575*B+offset+12)[0]==31
        out=root/f'mapped-full-{table_allocator}'
        run(inspector,image,'--extract',out)
        assert all((out/'DATA'/name).read_bytes()==replacement.read_bytes() for name in names)
        run(editor,image,'add','DATA/EXTRA.BIN',replacement,success=False)
        assert image.read_bytes()==full
        run(editor,image,'delete','DATA/'+names[0])
        run(editor,image,'add','DATA/'+names[0],replacement)
        reused_dir=image.read_bytes()
        assert struct.unpack_from('<I',reused_dir,lvid+80)[0]==0
        assert struct.unpack_from('<II',reused_dir,dir_at+176)==(2016,31)
        args=[]
        for name in names:args.extend(('delete','DATA/'+name))
        run(editor,image,'batch',*args)
        run(editor,image,'delete','DATA')
        final=image.read_bytes()
        assert final[560*B:576*B]==bytes(16*B)
        assert final[576*B:592*B]==only_spare[576*B:592*B]
        assert final[316*B:332*B]==only_spare[316*B:332*B]
        assert final[280*B:282*B]==only_spare[280*B:282*B]
        assert struct.unpack_from('<I',final,lvid+80)[0]==len(initial)

        # Two active packets with no contiguous run for a directory.
        fragmented=bytearray(raw)
        for loc in (280,281):
            p32(fragmented,loc*B+64,48)
            update_tag(fragmented,loc*B,72,loc)
        fragmented[348*B:364*B]=b'Q'*(16*B)
        initial_frag=set_free(fragmented,[(16,16),(40,5),(48,1)])
        image.write_bytes(fragmented)
        replacement.write_bytes(b'FRAGMENTED DIRECTORY PAYLOAD')
        names=[f'M{i:02d}-'+'z'*99 for i in range(19)]
        args=['mkdir','FRAG']
        for name in names:args.extend(('add','FRAG/'+name,replacement))
        result=run(editor,image,'batchcancelstagedfixed',*args,success=False)
        assert result.returncode==3,(result.stdout,result.stderr)
        assert image.read_bytes()==fragmented
        run(editor,image,'batch',*args)
        multi=image.read_bytes()
        dir_fe=340*B
        assert struct.unpack_from('<I',multi,dir_fe+172)[0]==16
        assert struct.unpack_from('<IIII',multi,dir_fe+176)==(B,31,19*144-B,48)
        assert struct.unpack_from('<Q',multi,dir_fe+64)[0]==2
        assert struct.unpack_from('<I',multi,lvid+80)[0]==0
        stream=multi[575*B:576*B]+multi[576*B:577*B]
        for i in range(19):
            pos=i*144
            assert struct.unpack_from('<I',stream,pos+12)[0]==(31 if pos<B else 48)
        assert multi[577*B:592*B]==fragmented[577*B:592*B]
        assert multi[316*B:332*B]==fragmented[316*B:332*B]
        assert multi[348*B:364*B]==fragmented[348*B:364*B]
        assert multi[280*B:282*B]==fragmented[280*B:282*B]
        out=root/f'multi-sparable-{table_allocator}'
        run(inspector,image,'--extract',out)
        assert all((out/'FRAG'/name).read_bytes()==replacement.read_bytes() for name in names)
        # FID at 2016 crosses the two independently mapped blocks.
        crossing_name=names[14]
        result=run(editor,image,'batchcancelstagedfixed','delete',
                   'FRAG/'+crossing_name,success=False)
        assert result.returncode==3,(result.stdout,result.stderr)
        assert image.read_bytes()==multi
        run(editor,image,'delete','FRAG/'+crossing_name)
        deleted=image.read_bytes()
        assert deleted[575*B+2016+18]&4
        assert struct.unpack_from('<I',deleted,lvid+80)[0]==1
        run(editor,image,'add','FRAG/'+crossing_name,replacement)
        reused_multi=image.read_bytes()
        assert struct.unpack_from('<I',reused_multi,lvid+80)[0]==0
        assert struct.unpack_from('<IIII',reused_multi,dir_fe+176)==(B,31,19*144-B,48)
        out=root/f'multi-sparable-reused-{table_allocator}'
        run(inspector,image,'--extract',out)
        assert all((out/'FRAG'/name).read_bytes()==replacement.read_bytes() for name in names)
        bad_multi=bytearray(reused_multi)
        p32(bad_multi,dir_fe+176,B-4)
        p32(bad_multi,dir_fe+184,19*144-B+4)
        update_tag(bad_multi,dir_fe,192,40)
        image.write_bytes(bad_multi)
        run(editor,image,'delete','FRAG/'+crossing_name,success=False)
        assert image.read_bytes()==bad_multi
        image.write_bytes(reused_multi)
        args=[]
        for name in names:args.extend(('delete','FRAG/'+name))
        run(editor,image,'batch',*args)
        run(editor,image,'delete','FRAG')
        reclaimed=image.read_bytes()
        assert reclaimed[560*B:577*B]==bytes(17*B)
        assert reclaimed[577*B:592*B]==fragmented[577*B:592*B]
        assert reclaimed[316*B:332*B]==fragmented[316*B:332*B]
        assert reclaimed[348*B:364*B]==fragmented[348*B:364*B]
        assert struct.unpack_from('<I',reclaimed,lvid+80)[0]==len(initial_frag)

        # Split ISO/UDF bridge. ISO owns physical sector 560 in the
        # spare pool and ordinary sector 340, despite free UDF bits.
        from test_iso_edit import fixture, both, read_image
        from test_images import iso_record
        bridge=bytearray(raw)
        optical=fixture(boot=True,boot_efi=True)
        for start,end in ((16,19),(20,22),(24,27)):
            bridge[start*B:end*B]=optical[start*B:end*B]
        both(bridge,16*B+80,len(bridge)//B)
        p16(bridge,24*B+38,4);p16(bridge,24*B+102,4)
        at=20*B
        while bridge[at]:at+=bridge[at]
        extra=iso_record(560,B,0,b'SPARE.BIN;1')+iso_record(340,B,0,b'ORDINARY.BIN;1')
        bridge[at:at+len(extra)]=extra
        bridge[560*B:561*B]=b'I'*B
        bridge[340*B:341*B]=b'O'*B
        original_bridge=set_free(bridge,[(16,16),(40,1)])
        bridge_image=root/f'sparable-bridge-{table_allocator}.iso'
        bridge_image.write_bytes(bridge)
        expected_iso=read_image(bridge_image)
        assert expected_iso['SPARE.BIN']==b'I'*B
        assert expected_iso['ORDINARY.BIN']==b'O'*B
        replacement.write_bytes(b'PRIVATE DATA'*550)
        result=run(editor,bridge_image,'batchcancelstagedfixed','mkdir','PRIVATE',
                   'add','PRIVATE/DATA.BIN',replacement,success=False)
        assert result.returncode==3,(result.stdout,result.stderr)
        assert bridge_image.read_bytes()==bridge
        run(editor,bridge_image,'batch','mkdir','PRIVATE','add','PRIVATE/DATA.BIN',replacement)
        edited=bridge_image.read_bytes()
        assert struct.unpack_from('<I',edited,561*B+12)[0]==17
        assert struct.unpack_from('<I',edited,562*B+12)[0]==18
        assert struct.unpack_from('<I',edited,562*B+180)[0]==19
        assert struct.unpack_from('<I',edited,lvid+80)[0]==len(original_bridge)-2-4
        assert edited[:256*B]==bridge[:256*B]
        assert edited[560*B:561*B]==bridge[560*B:561*B]
        assert edited[340*B:341*B]==bridge[340*B:341*B]
        assert edited[280*B:282*B]==bridge[280*B:282*B]
        assert edited[316*B:332*B]==bridge[316*B:332*B]
        assert edited[576*B:592*B]==bridge[576*B:592*B]
        assert read_image(bridge_image)==expected_iso
        out=root/f'sparable-bridge-extract-{table_allocator}'
        run(inspector,bridge_image,'--extract',out)
        assert (out/'PRIVATE'/'DATA.BIN').read_bytes()==replacement.read_bytes()
        run(editor,bridge_image,'delete','PRIVATE/DATA.BIN')
        run(editor,bridge_image,'delete','PRIVATE')
        freed_bridge=bridge_image.read_bytes()
        assert struct.unpack_from('<I',freed_bridge,lvid+80)[0]==len(original_bridge)
        assert read_image(bridge_image)==expected_iso
        # A same-name optical target is never silently created in UDF.
        run(editor,bridge_image,'add','SPARE.BIN',replacement,success=False)
        assert bridge_image.read_bytes()==freed_bridge
        # A differently named UDF alias of the protected spare sector
        # must also be refused, including the old equal-length shortcut.
        alias_bridge=bytearray(bridge)
        p16(alias_bridge,fe+34,0);p32(alias_bridge,fe+172,8)
        p32(alias_bridge,fe+176,5);p32(alias_bridge,fe+180,16)
        p64(alias_bridge,fe+64,1);update_tag(alias_bridge,fe,184,2)
        set_free(alias_bridge,[(17,15),(40,1)])
        bridge_image.write_bytes(alias_bridge)
        replacement.write_bytes(b'ABCDE')
        run(editor,bridge_image,'add','hello',replacement,success=False)
        assert bridge_image.read_bytes()==alias_bridge

        # A shared regular file has a mapped FE AND mapped payload.
        # Both namespaces must be retargeted in one fixed-size edit.
        shared_bridge=bytearray(bridge)
        shared_fid=fid(317,'SPARE.BIN')
        update_tag(shared_fid,0,len(shared_fid),1)
        root_fids=fid(302,'hello')+shared_fid
        globals()['fe'](shared_bridge,301,root_fids,directory=True)
        shared_fe=561*B
        globals()['fe'](shared_bridge,561,b'')
        p16(shared_bridge,shared_fe+34,0)
        p64(shared_bridge,shared_fe+56,B)
        p64(shared_bridge,shared_fe+64,1)
        p32(shared_bridge,shared_fe+172,8)
        p32(shared_bridge,shared_fe+176,B)
        p32(shared_bridge,shared_fe+180,16)
        update_tag(shared_bridge,shared_fe,184,17)
        initial_shared=set_free(shared_bridge,[(18,14),(40,1)])
        bridge_image.write_bytes(shared_bridge)
        before_shared=read_image(bridge_image)
        new_shared=b'SHARED'*1000
        replacement.write_bytes(new_shared)
        result=run(editor,bridge_image,'batchcancelstagedfixed','add',
                   'SPARE.BIN',replacement,success=False)
        assert result.returncode==3,(result.stdout,result.stderr)
        assert bridge_image.read_bytes()==shared_bridge
        run(editor,bridge_image,'add','SPARE.BIN',replacement)
        updated_shared=bridge_image.read_bytes()
        assert len(updated_shared)==len(shared_bridge)
        assert struct.unpack_from('<I',updated_shared,shared_fe+12)[0]==17
        assert struct.unpack_from('<II',updated_shared,shared_fe+176)==(len(new_shared),18)
        assert updated_shared[560*B:561*B]==shared_bridge[560*B:561*B]
        assert updated_shared[562*B:562*B+len(new_shared)]==new_shared
        assert struct.unpack_from('<I',updated_shared,lvid+80)[0]==len(initial_shared)-3+1
        before_shared['SPARE.BIN']=new_shared
        assert read_image(bridge_image)==before_shared
        out=root/f'sparable-shared-{table_allocator}'
        run(inspector,bridge_image,'--extract',out)
        assert (out/'SPARE.BIN').read_bytes()==new_shared
        assert (out/'hello').read_bytes()==b'world'
        assert updated_shared[24*B:27*B]==shared_bridge[24*B:27*B]
        assert updated_shared[280*B:282*B]==shared_bridge[280*B:282*B]
        assert updated_shared[316*B:332*B]==shared_bridge[316*B:332*B]
        assert updated_shared[576*B:592*B]==shared_bridge[576*B:592*B]
        result=run(editor,bridge_image,'batchcancelstagedfixed','delete',
                   'SPARE.BIN',success=False)
        assert result.returncode==3,(result.stdout,result.stderr)
        assert bridge_image.read_bytes()==updated_shared
        run(editor,bridge_image,'delete','SPARE.BIN')
        deleted_shared=bridge_image.read_bytes()
        del before_shared['SPARE.BIN']
        assert read_image(bridge_image)==before_shared
        assert deleted_shared[561*B:562*B]==bytes(B)
        assert deleted_shared[562*B:565*B]==updated_shared[562*B:565*B]
        assert struct.unpack_from('<I',deleted_shared,lvid+80)[0]==len(initial_shared)+2
        out=root/f'sparable-shared-deleted-{table_allocator}'
        run(inspector,bridge_image,'--extract',out)
        assert not (out/'SPARE.BIN').exists()
        assert (out/'hello').read_bytes()==b'world'

        # Fully mirrored optical/UDF tree, with a shared file in the
        # active spare packet. An ordinary ISO directory can be updated
        # in place even when the only free UDF sectors are mapped.
        from test_iso_edit import validate_path_tables
        mirrored=bytearray(shared_bridge)
        records=iso_record(20,B,2,b'\x00')+iso_record(20,B,2,b'\x01')+iso_record(560,B,0,b'SPARE.BIN;1')
        mirrored[20*B:21*B]=bytes(B)
        mirrored[20*B:20*B+len(records)]=records
        globals()['fe'](mirrored,301,shared_fid,directory=True)
        initial_mirror=set_free(mirrored,[(18,14)])
        bridge_image.write_bytes(mirrored)
        assert read_image(bridge_image)=={'SPARE.BIN':b'I'*B}
        replacement.write_bytes(b'MIRRORED ADDITION'*400)
        payload_bytes=replacement.read_bytes()
        blocks=(len(payload_bytes)+B-1)//B
        result=run(editor,bridge_image,'batchcancelstagedfixed','add',
                   'NEW.BIN',replacement,success=False)
        assert result.returncode==3,(result.stdout,result.stderr)
        assert bridge_image.read_bytes()==mirrored
        run(editor,bridge_image,'add','NEW.BIN',replacement)
        added=bridge_image.read_bytes()
        assert len(added)==len(mirrored)
        assert struct.unpack_from('<I',added,562*B+12)[0]==18
        assert struct.unpack_from('<II',added,562*B+176)==(len(payload_bytes),19)
        assert read_image(bridge_image)=={'SPARE.BIN':b'I'*B,'NEW.BIN':payload_bytes}
        assert struct.unpack_from('<I',added,lvid+80)[0]==len(initial_mirror)-1-blocks
        assert added[24*B:27*B]==mirrored[24*B:27*B]
        assert added[280*B:282*B]==mirrored[280*B:282*B]
        assert added[316*B:332*B]==mirrored[316*B:332*B]
        assert added[560*B:562*B]==mirrored[560*B:562*B]
        assert added[576*B:592*B]==mirrored[576*B:592*B]
        out=root/f'sparable-mirror-added-{table_allocator}'
        run(inspector,bridge_image,'--extract',out)
        assert (out/'NEW.BIN').read_bytes()==payload_bytes
        assert (out/'SPARE.BIN').read_bytes()==b'I'*B

        # A new optical directory and path tables require four ordinary
        # sectors; a spare-only free map must fail without a private
        # UDF downgrade, even though the UDF mkdir alone would fit.
        bridge_image.write_bytes(mirrored)
        run(editor,bridge_image,'mkdir','FOLDER',success=False)
        assert bridge_image.read_bytes()==mirrored
        with_tree=bytearray(mirrored)
        initial_tree=set_free(with_tree,[(18,14),(40,4)])
        bridge_image.write_bytes(with_tree)
        result=run(editor,bridge_image,'batchcancelstagedfixed','mkdir','FOLDER',
                   'add','FOLDER/NEW.BIN',replacement,success=False)
        assert result.returncode==3,(result.stdout,result.stderr)
        assert bridge_image.read_bytes()==with_tree
        run(editor,bridge_image,'batch','mkdir','FOLDER','add','FOLDER/NEW.BIN',replacement)
        tree_image=bridge_image.read_bytes()
        assert len(tree_image)==len(with_tree)
        assert read_image(bridge_image)=={
            'SPARE.BIN':b'I'*B,'FOLDER/':None,'FOLDER/NEW.BIN':payload_bytes}
        validate_path_tables(bridge_image)
        assert struct.unpack_from('<I',tree_image,16*B+158)[0]==340
        assert struct.unpack_from('<I',tree_image,562*B+12)[0]==18
        assert struct.unpack_from('<I',tree_image,563*B+12)[0]==19
        assert struct.unpack_from('<II',tree_image,563*B+176)==(len(payload_bytes),20)
        assert struct.unpack_from('<I',tree_image,lvid+80)[0]==len(initial_tree)-4-2-blocks
        assert tree_image[24*B:27*B]==with_tree[24*B:27*B]
        assert tree_image[280*B:282*B]==with_tree[280*B:282*B]
        assert tree_image[316*B:332*B]==with_tree[316*B:332*B]
        assert tree_image[560*B:562*B]==with_tree[560*B:562*B]
        assert tree_image[576*B:592*B]==with_tree[576*B:592*B]
        out=root/f'sparable-mirror-tree-{table_allocator}'
        run(inspector,bridge_image,'--extract',out)
        assert (out/'FOLDER'/'NEW.BIN').read_bytes()==payload_bytes
        assert (out/'SPARE.BIN').read_bytes()==b'I'*B

        # Fixed-size partitioned Sparable Bridge. A separately addressed
        # partition deliberately occupies a FREE active spare sector.
        # MBR and GPT use the same physical guard, not logical LBAs.
        def partition_envelope(data,kind,protected_lba):
            data=bytearray(data)
            if kind=='gpt':
                return vat_gpt_envelope(data,efi_lba=protected_lba)
            data[0:32]=bytes(range(32))
            data[446:454]=bytes((0x80,0,1,0,0x17,0xfe,0xff,0xff))
            p32(data,454,0);p32(data,458,len(data)//512)
            data[466]=0xef
            p32(data,470,protected_lba*4+1);p32(data,474,1)
            data[510:512]=b'\x55\xaa'
            return data
        for envelope_kind in ('mbr','gpt'):
            partitioned=partition_envelope(bridge,envelope_kind,563)
            initial_partitioned=set_free(partitioned,[(17,15)])
            bridge_image.write_bytes(partitioned)
            private_payload=b'PARTITION SAFE'*400
            replacement.write_bytes(private_payload)
            result=run(editor,bridge_image,'batchcancelstagedfixed','mkdir','PRIVATE',
                'add','PRIVATE/DATA.BIN',replacement,success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==partitioned
            run(editor,bridge_image,'batch','mkdir','PRIVATE',
                'add','PRIVATE/DATA.BIN',replacement)
            edited_partitioned=bridge_image.read_bytes()
            assert len(edited_partitioned)==len(partitioned)
            assert edited_partitioned[:256*B]==partitioned[:256*B]
            assert edited_partitioned[563*B:564*B]==partitioned[563*B:564*B]
            assert edited_partitioned[560*B:561*B]==partitioned[560*B:561*B]
            assert edited_partitioned[280*B:282*B]==partitioned[280*B:282*B]
            assert edited_partitioned[316*B:332*B]==partitioned[316*B:332*B]
            assert edited_partitioned[576*B:]==partitioned[576*B:]
            assert struct.unpack_from('<I',edited_partitioned,561*B+12)[0]==17
            assert struct.unpack_from('<I',edited_partitioned,562*B+12)[0]==18
            assert struct.unpack_from('<I',edited_partitioned,562*B+180)[0]==20
            assert read_image(bridge_image)==expected_iso
            out=root/f'sparable-partition-private-{envelope_kind}-{table_allocator}'
            run(inspector,bridge_image,'--extract',out)
            assert (out/'PRIVATE'/'DATA.BIN').read_bytes()==private_payload
            run(editor,bridge_image,'delete','PRIVATE/DATA.BIN')
            run(editor,bridge_image,'delete','PRIVATE')
            freed=bridge_image.read_bytes()
            assert struct.unpack_from('<I',freed,lvid+80)[0]==len(initial_partitioned)
            assert freed[563*B:564*B]==partitioned[563*B:564*B]
            assert freed[:256*B]==partitioned[:256*B]
            assert freed[576*B:]==partitioned[576*B:]

            # Shared additions including a new optical tree reserve only
            # ordinary sectors. Both GPT copies and all partition bytes
            # must survive the optical callback as well as UDF staging.
            mirrored_partitioned=partition_envelope(mirrored,envelope_kind,563)
            initial_partitioned_tree=set_free(mirrored_partitioned,[(18,14),(40,4)])
            bridge_image.write_bytes(mirrored_partitioned)
            replacement.write_bytes(payload_bytes)
            result=run(editor,bridge_image,'batchcancelstagedfixed','mkdir','FOLDER',
                'add','FOLDER/NEW.BIN',replacement,success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==mirrored_partitioned
            run(editor,bridge_image,'batch','mkdir','FOLDER',
                'add','FOLDER/NEW.BIN',replacement)
            new_partitioned=bridge_image.read_bytes()
            assert len(new_partitioned)==len(mirrored_partitioned)
            assert read_image(bridge_image)=={'SPARE.BIN':b'I'*B,
                'FOLDER/':None,'FOLDER/NEW.BIN':payload_bytes}
            assert struct.unpack_from('<I',new_partitioned,562*B+12)[0]==18
            assert struct.unpack_from('<I',new_partitioned,564*B+12)[0]==20
            assert struct.unpack_from('<I',new_partitioned,564*B+180)[0]==21
            assert struct.unpack_from('<I',new_partitioned,lvid+80)[0]==(
                len(initial_partitioned_tree)-4-2-blocks)
            assert new_partitioned[:16*B]==mirrored_partitioned[:16*B]
            assert new_partitioned[24*B:27*B]==mirrored_partitioned[24*B:27*B]
            assert new_partitioned[280*B:282*B]==mirrored_partitioned[280*B:282*B]
            assert new_partitioned[316*B:332*B]==mirrored_partitioned[316*B:332*B]
            assert new_partitioned[560*B:562*B]==mirrored_partitioned[560*B:562*B]
            assert new_partitioned[563*B:564*B]==mirrored_partitioned[563*B:564*B]
            assert new_partitioned[576*B:]==mirrored_partitioned[576*B:]
            validate_path_tables(bridge_image)
            out=root/f'sparable-partition-shared-{envelope_kind}-{table_allocator}'
            run(inspector,bridge_image,'--extract',out)
            assert (out/'FOLDER'/'NEW.BIN').read_bytes()==payload_bytes

            # An existing shared payload cannot be reclaimed if an
            # independent partition owns even part of that spare sector.
            alias_partitioned=partition_envelope(mirrored,envelope_kind,560)
            set_free(alias_partitioned,[(18,14),(40,4)])
            bridge_image.write_bytes(alias_partitioned)
            run(editor,bridge_image,'add','SPARE.BIN',replacement,success=False)
            assert bridge_image.read_bytes()==alias_partitioned
            if envelope_kind=='gpt':
                bad_partitioned=bytearray(mirrored_partitioned)
                bad_partitioned[-512+16]^=1
                bridge_image.write_bytes(bad_partitioned)
                run(editor,bridge_image,'add','BROKEN.BIN',replacement,success=False)
                assert bridge_image.read_bytes()==bad_partitioned
        replacement.write_bytes(payload_bytes)

        # A recognized Rock Ridge primary namespace has a CE-based NM
        # name in a free active spare sector. Raw ISO aliases, the CE
        # continuation, boot bytes and RRIP paths must all be preserved.
        rr_bridge=bytearray(bridge)
        sp=b'SP'+bytes((7,1,0xbe,0xef,0))
        er=b'ER'+bytes((18,1,10,0,0,1))+b'RRIP_1991A'
        dot=bytearray(iso_record(20,B,2,b'\x00')+sp+er)
        dot[0]=len(dot)
        rr_name=b'rr-spare'
        nm=b'NM'+bytes((5+len(rr_name),1,0))+rr_name
        ce=bytearray(b'CE'+bytes((28,1))+bytes(24))
        both(ce,4,563);both(ce,12,64);both(ce,20,len(nm))
        rr_record=bytearray(iso_record(560,B,0,b'SPARE.BIN;1')+ce)
        rr_record[0]=len(rr_record)
        original_root=dot+iso_record(20,B,2,b'\x01')+rr_record+iso_record(340,B,0,b'ORDINARY.BIN;1')
        rr_bridge[20*B:21*B]=bytes(B)
        rr_bridge[20*B:20*B+len(original_root)]=original_root
        rr_bridge[563*B+64:563*B+64+len(nm)]=nm
        for rr_envelope in ('plain','mbr'):
            rr_initial=(bytearray(rr_bridge) if rr_envelope=='plain' else
                        partition_envelope(rr_bridge,rr_envelope,575))
            initial_rr=set_free(rr_initial,[(17,15)])
            bridge_image.write_bytes(rr_initial)
            rr_payload=b'RRIP PRIVATE DATA'*300
            replacement.write_bytes(rr_payload)
            result=run(editor,bridge_image,'batchcancelstagedfixed','mkdir','PRIVATE',
                'add','PRIVATE/DATA.BIN',replacement,success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==rr_initial
            run(editor,bridge_image,'batch','mkdir','PRIVATE',
                'add','PRIVATE/DATA.BIN',replacement)
            rr_edited=bridge_image.read_bytes()
            assert len(rr_edited)==len(rr_initial)
            assert rr_edited[:256*B]==rr_initial[:256*B]
            assert rr_edited[563*B:564*B]==rr_initial[563*B:564*B]
            assert rr_edited[560*B:561*B]==rr_initial[560*B:561*B]
            assert rr_edited[280*B:282*B]==rr_initial[280*B:282*B]
            assert rr_edited[316*B:332*B]==rr_initial[316*B:332*B]
            assert rr_edited[575*B:]==rr_initial[575*B:]
            assert struct.unpack_from('<I',rr_edited,561*B+12)[0]==17
            assert struct.unpack_from('<I',rr_edited,562*B+12)[0]==18
            assert struct.unpack_from('<I',rr_edited,562*B+180)[0]==20
            assert struct.unpack_from('<I',rr_edited,lvid+80)[0]==(
                len(initial_rr)-2-(len(rr_payload)+B-1)//B)
            out=root/f'sparable-rrip-private-{rr_envelope}-{table_allocator}'
            run(inspector,bridge_image,'--extract',out)
            assert (out/'PRIVATE'/'DATA.BIN').read_bytes()==rr_payload
            assert (out/'hello').read_bytes()==b'world'
            for forbidden in ('rr-spare','SPARE.BIN','ORDINARY.BIN'):
                run(editor,bridge_image,'add',forbidden,replacement,success=False)
                assert bridge_image.read_bytes()==rr_edited
            run(editor,bridge_image,'delete','PRIVATE/DATA.BIN')
            run(editor,bridge_image,'delete','PRIVATE')
            rr_freed=bridge_image.read_bytes()
            assert struct.unpack_from('<I',rr_freed,lvid+80)[0]==len(initial_rr)
            assert rr_freed[563*B:564*B]==rr_initial[563*B:564*B]
            bad_rr=bytearray(rr_initial)
            bad_rr[563*B+64:563*B+66]=b'ZZ'
            bridge_image.write_bytes(bad_rr)
            run(editor,bridge_image,'add','UNKNOWN.BIN',replacement,success=False)
            assert bridge_image.read_bytes()==bad_rr
        replacement.write_bytes(payload_bytes)

        # RRIP + Joliet + UDF: the supplementary directory itself
        # occupies a mapped spare block, and its independent names
        # must be discovered even when the normal reader prefers RRIP.
        rr_joliet=bytearray(rr_bridge)
        supplemental=fixture(joliet=True)
        rr_joliet[18*B:19*B]=supplemental[17*B:18*B]
        both(rr_joliet,18*B+80,len(rr_joliet)//B)
        both(rr_joliet,18*B+158,564)
        rr_joliet[19*B:20*B]=supplemental[18*B:19*B]
        rr_joliet[23*B+1:23*B+6]=b'NSR02'
        for envelope_kind in ('plain','mbr','gpt'):
            rr_multi=(bytearray(rr_joliet) if envelope_kind=='plain' else
                      partition_envelope(rr_joliet,envelope_kind,575))
            jdir=iso_record(564,B,2,b'\x00')+iso_record(564,B,2,b'\x01')
            jdir+=iso_record(560,B,0,'joliet-spare;1'.encode('utf-16-be'))
            jdir+=iso_record(340,B,0,'joliet-ordinary;1'.encode('utf-16-be'))
            # Partitioned RRIP views may be independent, not paired.
            # Give Joliet its own additional payload in a free spare.
            if envelope_kind!='plain':
                jdir+=iso_record(565,B,0,'joliet-only;1'.encode('utf-16-be'))
                rr_multi[565*B:566*B]=b'J'*B
            rr_multi[564*B:565*B]=bytes(B)
            rr_multi[564*B:564*B+len(jdir)]=jdir
            initial_multi=set_free(rr_multi,[(17,15)])
            bridge_image.write_bytes(rr_multi)
            rr_multi_payload=b'THREE VIEWS'*700
            replacement.write_bytes(rr_multi_payload)
            args=['mkdir','PRIVATE','add','PRIVATE/DATA.BIN',replacement]
            result=run(editor,bridge_image,'batchcancelstagedfixed',*args,success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==rr_multi
            run(editor,bridge_image,'batch',*args)
            rr_multi_edited=bridge_image.read_bytes()
            assert len(rr_multi_edited)==len(rr_multi)
            assert rr_multi_edited[:256*B]==rr_multi[:256*B]
            assert rr_multi_edited[563*B:565*B]==rr_multi[563*B:565*B]
            if envelope_kind!='plain':
                assert rr_multi_edited[565*B:566*B]==rr_multi[565*B:566*B]
            assert rr_multi_edited[575*B:]==rr_multi[575*B:]
            assert struct.unpack_from('<I',rr_multi_edited,562*B+180)[0]==(
                21 if envelope_kind=='plain' else 22)
            assert struct.unpack_from('<I',rr_multi_edited,lvid+80)[0]==(
                len(initial_multi)-2-(len(rr_multi_payload)+B-1)//B)
            out=root/f'sparable-rrip-joliet-{envelope_kind}-{table_allocator}'
            run(inspector,bridge_image,'--extract',out)
            assert (out/'PRIVATE'/'DATA.BIN').read_bytes()==rr_multi_payload
            forbidden=['rr-spare','SPARE.BIN','ORDINARY.BIN',
                       'joliet-spare','joliet-ordinary']
            if envelope_kind!='plain':forbidden.append('joliet-only')
            for name in forbidden:
                run(editor,bridge_image,'add',name,replacement,success=False)
                assert bridge_image.read_bytes()==rr_multi_edited
            run(editor,bridge_image,'delete','PRIVATE/DATA.BIN')
            run(editor,bridge_image,'delete','PRIVATE')
            freed_multi=bridge_image.read_bytes()
            assert struct.unpack_from('<I',freed_multi,lvid+80)[0]==len(initial_multi)
            assert freed_multi[563*B:565*B]==rr_multi[563*B:565*B]
            # No fallback to RRIP when the actual Joliet tree is malformed.
            malformed=bytearray(rr_multi)
            malformed[564*B]=1
            bridge_image.write_bytes(malformed)
            run(editor,bridge_image,'add','BROKEN.BIN',replacement,success=False)
            assert bridge_image.read_bytes()==malformed
        replacement.write_bytes(payload_bytes)

        # Equal-length shared RRIP replacement uses the actual mapped
        # payload and keeps the CE name, both optical trees and all
        # partition bytes unchanged. The mapped FE remains at 561.
        shared_rr_fid=fid(317,'rr-spare')
        update_tag(shared_rr_fid,0,len(shared_rr_fid),1)
        for rr_kind in ('rr-only','plain','mbr','gpt'):
            rr_equal=bytearray(rr_bridge if rr_kind=='rr-only' else rr_joliet)
            if rr_kind!='rr-only':
                jdir=iso_record(564,B,2,b'\x00')+iso_record(564,B,2,b'\x01')
                jdir+=iso_record(560,B,0,'joliet-spare;1'.encode('utf-16-be'))
                jdir+=iso_record(340,B,0,'joliet-ordinary;1'.encode('utf-16-be'))
                rr_equal[564*B:565*B]=bytes(B)
                rr_equal[564*B:564*B+len(jdir)]=jdir
            if rr_kind in ('mbr','gpt'):
                rr_equal=partition_envelope(rr_equal,rr_kind,575)
            globals()['fe'](rr_equal,301,fid(302,'hello')+shared_rr_fid,directory=True)
            rr_equal[561*B:562*B]=shared_bridge[561*B:562*B]
            initial_equal=set_free(rr_equal,[(18,14)])
            bridge_image.write_bytes(rr_equal)
            equal_source=b'R'*B
            replacement.write_bytes(equal_source)
            result=run(editor,bridge_image,'batchcancelstagedfixed','add',
                       'rr-spare',replacement,success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==rr_equal
            run(editor,bridge_image,'add','rr-spare',replacement)
            replaced_rr=bridge_image.read_bytes()
            assert len(replaced_rr)==len(rr_equal)
            assert replaced_rr[560*B:561*B]==equal_source
            assert replaced_rr[561*B:562*B]==rr_equal[561*B:562*B]
            assert replaced_rr[:560*B]==rr_equal[:560*B]
            assert replaced_rr[561*B:]==rr_equal[561*B:]
            assert struct.unpack_from('<I',replaced_rr,lvid+80)[0]==len(initial_equal)
            out=root/f'sparable-rrip-equal-{rr_kind}-{table_allocator}'
            run(inspector,bridge_image,'--extract',out)
            assert (out/'rr-spare').read_bytes()==equal_source

            # Existing equal-length shared and UDF-private replacements
            # must commit once, in either input order, without optical
            # metadata changes or free-space drift.
            rr_shared_source=root/'rr-mixed-shared.bin'
            rr_private_source=root/'rr-mixed-private.bin'
            rr_shared_source.write_bytes(b'Q'*B)
            rr_private_source.write_bytes(b'HELLO')
            mixed_args=['add','hello',rr_private_source,
                        'add','rr-spare',rr_shared_source]
            result=run(editor,bridge_image,'batchcancelstagedfixed',
                       *mixed_args,success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==replaced_rr
            for mixed_order in (mixed_args,mixed_args[3:]+mixed_args[:3]):
                run(editor,bridge_image,'batch',*mixed_order)
                mixed_rr=bridge_image.read_bytes()
                assert len(mixed_rr)==len(replaced_rr)
                assert mixed_rr[:256*B]==replaced_rr[:256*B]
                assert mixed_rr[560*B:561*B]==b'Q'*B
                assert mixed_rr[561*B:562*B]==replaced_rr[561*B:562*B]
                assert mixed_rr[563*B:565*B]==replaced_rr[563*B:565*B]
                assert mixed_rr[575*B:]==replaced_rr[575*B:]
                assert struct.unpack_from('<I',mixed_rr,lvid+80)[0]==len(initial_equal)
                mixed_out=root/f'rr-mixed-{rr_kind}-{table_allocator}-{mixed_order[1]}'
                run(inspector,bridge_image,'--extract',mixed_out)
                assert (mixed_out/'rr-spare').read_bytes()==b'Q'*B
                assert (mixed_out/'hello').read_bytes()==b'HELLO'
                bridge_image.write_bytes(replaced_rr)

            # Grow the independent embedded file into external runs
            # while the shared RRIP payload stays at its original LBA.
            private_growth=b'P'*(B+17)
            rr_private_source.write_bytes(private_growth)
            result=run(editor,bridge_image,'batchcancelstagedfixed',
                       *mixed_args,success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==replaced_rr
            for mixed_order in (mixed_args,mixed_args[3:]+mixed_args[:3]):
                run(editor,bridge_image,'batch',*mixed_order)
                grown_private=bridge_image.read_bytes()
                assert len(grown_private)==len(replaced_rr)
                assert grown_private[:256*B]==replaced_rr[:256*B]
                assert grown_private[560*B:561*B]==b'Q'*B
                assert grown_private[561*B:562*B]==replaced_rr[561*B:562*B]
                assert grown_private[563*B:564*B]==replaced_rr[563*B:564*B]
                if rr_kind!='rr-only':
                    assert grown_private[564*B:565*B]==replaced_rr[564*B:565*B]
                assert grown_private[575*B:]==replaced_rr[575*B:]
                assert struct.unpack_from('<I',grown_private,lvid+80)[0]==len(initial_equal)-2
                growth_out=root/f'rr-private-growth-{rr_kind}-{table_allocator}-{mixed_order[1]}'
                run(inspector,bridge_image,'--extract',growth_out)
                assert (growth_out/'rr-spare').read_bytes()==b'Q'*B
                assert (growth_out/'hello').read_bytes()==private_growth
                bridge_image.write_bytes(replaced_rr)

            # Insufficient independent allocation must not publish
            # even the otherwise valid shared replacement.
            rr_private_source.write_bytes(b'P'*(B*32))
            run(editor,bridge_image,'batch',*mixed_args,success=False)
            assert bridge_image.read_bytes()==replaced_rr

            # Delete a private regular file with the shared replacement.
            # Exercise both embedded and external data reclamation.
            for private_external in (False,True):
                bridge_image.write_bytes(replaced_rr)
                if private_external:
                    rr_private_source.write_bytes(private_growth)
                    run(editor,bridge_image,'add','hello',rr_private_source)
                before_delete=bridge_image.read_bytes()
                free_before=struct.unpack_from('<I',before_delete,lvid+80)[0]
                delete_args=['delete','hello','add','rr-spare',rr_shared_source]
                result=run(editor,bridge_image,'batchcancelstagedfixed',
                           *delete_args,success=False)
                assert result.returncode==3,(result.stdout,result.stderr)
                assert bridge_image.read_bytes()==before_delete
                run(editor,bridge_image,'batch',*delete_args)
                mixed_delete=bridge_image.read_bytes()
                assert len(mixed_delete)==len(before_delete)
                assert mixed_delete[:256*B]==before_delete[:256*B]
                assert mixed_delete[560*B:561*B]==b'Q'*B
                assert mixed_delete[563*B:564*B]==before_delete[563*B:564*B]
                if rr_kind!='rr-only':
                    assert mixed_delete[564*B:565*B]==before_delete[564*B:565*B]
                assert mixed_delete[575*B:]==before_delete[575*B:]
                assert struct.unpack_from('<I',mixed_delete,lvid+80)[0]==(
                    free_before+(3 if private_external else 1))
                deleted_out=root/f'rr-private-delete-{rr_kind}-{table_allocator}-{private_external}'
                run(inspector,bridge_image,'--extract',deleted_out)
                assert not (deleted_out/'hello').exists()
                assert (deleted_out/'rr-spare').read_bytes()==b'Q'*B

            # Create a regular file and empty subdirectory beneath an
            # established private parent in the same atomic transaction.
            bridge_image.write_bytes(replaced_rr)
            run(editor,bridge_image,'mkdir','PRIVATE')
            before_add=bridge_image.read_bytes()
            free_before=struct.unpack_from('<I',before_add,lvid+80)[0]
            rr_private_source.write_bytes(b'NEW')
            add_args=['add','PRIVATE/NEW.BIN',rr_private_source,
                      'mkdir','PRIVATE/EMPTY','add','rr-spare',rr_shared_source]
            result=run(editor,bridge_image,'batchcancelstagedfixed',
                       *add_args,success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==before_add
            run(editor,bridge_image,'batch',*add_args)
            mixed_added=bridge_image.read_bytes()
            assert len(mixed_added)==len(before_add)
            assert mixed_added[:256*B]==before_add[:256*B]
            assert mixed_added[560*B:561*B]==b'Q'*B
            assert mixed_added[563*B:564*B]==before_add[563*B:564*B]
            if rr_kind!='rr-only':
                assert mixed_added[564*B:565*B]==before_add[564*B:565*B]
            assert mixed_added[575*B:]==before_add[575*B:]
            assert struct.unpack_from('<I',mixed_added,lvid+80)[0]==free_before-2
            added_out=root/f'rr-private-add-{rr_kind}-{table_allocator}'
            run(inspector,bridge_image,'--extract',added_out)
            assert (added_out/'rr-spare').read_bytes()==b'Q'*B
            assert (added_out/'PRIVATE'/'NEW.BIN').read_bytes()==b'NEW'
            assert (added_out/'PRIVATE'/'EMPTY').is_dir()

            # Empty private directories may be reclaimed in the same
            # transaction, but a nonempty subtree or a pending child
            # addition must not be implicitly removed.
            for private_args in (['add','NEW.BIN',rr_private_source],
                                 ['add','MISSING/NEW.BIN',rr_private_source],
                                 ['delete','PRIVATE'],
                                 ['delete','PRIVATE/EMPTY',
                                  'add','PRIVATE/EMPTY/NEW.BIN',rr_private_source]):
                run(editor,bridge_image,'batch','add','rr-spare',
                    rr_shared_source,*private_args,success=False)
                assert bridge_image.read_bytes()==mixed_added
            rr_shared_source.write_bytes(b'D'*B)
            remove_dir_args=['delete','PRIVATE/EMPTY','add','rr-spare',rr_shared_source]
            result=run(editor,bridge_image,'batchcancelstagedfixed',
                       *remove_dir_args,success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==mixed_added
            run(editor,bridge_image,'batch',*remove_dir_args)
            mixed_removed_dir=bridge_image.read_bytes()
            assert len(mixed_removed_dir)==len(mixed_added)
            assert mixed_removed_dir[:256*B]==mixed_added[:256*B]
            assert mixed_removed_dir[560*B:561*B]==b'D'*B
            assert mixed_removed_dir[563*B:564*B]==mixed_added[563*B:564*B]
            if rr_kind!='rr-only':
                assert mixed_removed_dir[564*B:565*B]==mixed_added[564*B:565*B]
            assert mixed_removed_dir[575*B:]==mixed_added[575*B:]
            assert struct.unpack_from('<I',mixed_removed_dir,lvid+80)[0]==free_before-1
            removed_dir_out=root/f'rr-private-rmdir-{rr_kind}-{table_allocator}'
            run(inspector,bridge_image,'--extract',removed_dir_out)
            assert (removed_dir_out/'rr-spare').read_bytes()==b'D'*B
            assert (removed_dir_out/'PRIVATE'/'NEW.BIN').read_bytes()==b'NEW'
            assert not (removed_dir_out/'PRIVATE'/'EMPTY').exists()
            rr_shared_source.write_bytes(b'Q'*B)
            bridge_image.write_bytes(replaced_rr)

            if rr_kind!='rr-only':
                replacement.write_bytes(equal_source+b'X')
                run(editor,bridge_image,'add','rr-spare',replacement,success=False)
                assert bridge_image.read_bytes()==replaced_rr
            replacement.write_bytes(equal_source)
            if rr_kind!='rr-only':
                # The supplementary directory is inside an active spare.
                run(editor,bridge_image,'delete','rr-spare',success=False)
                assert bridge_image.read_bytes()==replaced_rr
            else:
                result=run(editor,bridge_image,'batchcancelstagedfixed',
                           'delete','rr-spare',success=False)
                assert result.returncode==3,(result.stdout,result.stderr)
                assert bridge_image.read_bytes()==replaced_rr
                run(editor,bridge_image,'delete','rr-spare')
                removed_rr=bridge_image.read_bytes()
                assert len(removed_rr)==len(replaced_rr)
                assert read_image(bridge_image)=={'ORDINARY.BIN':b'O'*B}
                assert removed_rr[560*B:561*B]==equal_source
                assert removed_rr[561*B:562*B]==bytes(B)
                assert removed_rr[563*B:564*B]==replaced_rr[563*B:564*B]
                assert struct.unpack_from('<I',removed_rr,lvid+80)[0]==len(initial_equal)+2
            if rr_kind=='rr-only':
                alias=bytearray(rr_equal)
                pos=20*B+len(original_root)
                rec=iso_record(560,B,0,b'ALIAS.BIN;1')
                alias[pos:pos+len(rec)]=rec
                bridge_image.write_bytes(alias)
                run(editor,bridge_image,'add','rr-spare',replacement,success=False)
                assert bridge_image.read_bytes()==alias
                partition_alias=partition_envelope(rr_equal,'mbr',560)
                bridge_image.write_bytes(partition_alias)
                run(editor,bridge_image,'add','rr-spare',replacement,success=False)
                assert bridge_image.read_bytes()==partition_alias

                # Primary-only RRIP resize: preserve the old shared
                # payload and every RRIP byte except the two optical
                # directory fields. The UDF FE keeps its logical ICB.
                for resize_envelope in ('plain','mbr','gpt'):
                    base=(bytearray(rr_equal) if resize_envelope=='plain' else
                          partition_envelope(rr_equal,resize_envelope,575))
                    initial_resize=set_free(base,[(18,14)])
                    bridge_image.write_bytes(base)
                    resize_payload=b'NEW RRIP DATA'*500
                    replacement.write_bytes(resize_payload)
                    result=run(editor,bridge_image,'batchcancelstagedfixed',
                        'add','rr-spare',replacement,success=False)
                    assert result.returncode==3,(result.stdout,result.stderr)
                    assert bridge_image.read_bytes()==base
                    run(editor,bridge_image,'add','rr-spare',replacement)
                    grown=bridge_image.read_bytes()
                    record_at=20*B+len(dot)+len(iso_record(20,B,2,b'\x01'))
                    new_lba,new_len=struct.unpack_from('<II',grown,record_at+2)[0],struct.unpack_from('<I',grown,record_at+10)[0]
                    assert new_len==len(resize_payload)
                    assert new_lba>=564
                    assert grown[new_lba*B:new_lba*B+new_len]==resize_payload
                    assert int.from_bytes(grown[record_at+6:record_at+10],'big')==new_lba
                    assert int.from_bytes(grown[record_at+14:record_at+18],'big')==new_len
                    assert len(grown)==len(base)
                    restored=bytearray(grown[:256*B])
                    restored[record_at+2:record_at+18]=base[record_at+2:record_at+18]
                    assert restored==base[:256*B]
                    assert grown[560*B:561*B]==base[560*B:561*B]
                    assert grown[563*B:564*B]==base[563*B:564*B]
                    assert grown[575*B:]==base[575*B:]
                    assert struct.unpack_from('<I',grown,561*B+12)[0]==17
                    assert struct.unpack_from('<II',grown,561*B+176)==(
                        new_len,new_lba-560+16)
                    allocated=(new_len+B-1)//B
                    assert struct.unpack_from('<I',grown,lvid+80)[0]==(
                        len(initial_resize)-allocated+1)
                    assert read_image(bridge_image)['SPARE.BIN']==resize_payload
                    out=root/f'sparable-rrip-resize-{resize_envelope}-{table_allocator}'
                    run(inspector,bridge_image,'--extract',out)
                    assert (out/'rr-spare').read_bytes()==resize_payload
                    # Shrink still requires external shared allocation.
                    replacement.write_bytes(b'SMALL RRIP')
                    run(editor,bridge_image,'add','rr-spare',replacement)
                    shrunk=bridge_image.read_bytes()
                    assert read_image(bridge_image)['SPARE.BIN']==b'SMALL RRIP'
                    assert shrunk[new_lba*B:(new_lba+allocated)*B]==grown[new_lba*B:(new_lba+allocated)*B]
                    assert struct.unpack_from('<I',shrunk,lvid+80)[0]==len(initial_resize)
                    # A valid allocator with insufficient contiguous
                    # capacity must fail without changing a single byte.
                    insufficient=bytearray(base)
                    set_free(insufficient,[(18,1),(20,1)])
                    bridge_image.write_bytes(insufficient)
                    replacement.write_bytes(resize_payload)
                    run(editor,bridge_image,'add','rr-spare',replacement,success=False)
                    assert bridge_image.read_bytes()==insufficient
        # Fully mirrored flat RRIP roots: one new shared regular file
        # may fit in the existing primary and supplementary sectors.
        for root_kind in ('rr-only','plain','mbr','gpt'):
            rr_root=bytearray(rr_bridge if root_kind=='rr-only' else rr_joliet)
            root_records=dot+iso_record(20,B,2,b'\x01')+rr_record
            rr_root[20*B:21*B]=bytes(B)
            rr_root[20*B:20*B+len(root_records)]=root_records
            if root_kind!='rr-only':
                both(rr_root,18*B+158,341)
                jroot=iso_record(341,B,2,b'\x00')+iso_record(341,B,2,b'\x01')
                jroot+=iso_record(560,B,0,'joliet-spare;1'.encode('utf-16-be'))
                rr_root[341*B:342*B]=bytes(B)
                rr_root[341*B:341*B+len(jroot)]=jroot
            if root_kind in ('mbr','gpt'):
                rr_root=partition_envelope(rr_root,root_kind,575)
            globals()['fe'](rr_root,301,shared_rr_fid,directory=True)
            rr_root[561*B:562*B]=shared_bridge[561*B:562*B]
            initial_root=set_free(rr_root,[(18,14)])
            bridge_image.write_bytes(rr_root)
            root_payload=b'ROOT ADDITION'*200
            replacement.write_bytes(root_payload)
            result=run(editor,bridge_image,'batchcancelstagedfixed',
                       'add','NEW.BIN',replacement,success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==rr_root
            run(editor,bridge_image,'add','NEW.BIN',replacement)
            root_added=bridge_image.read_bytes()
            assert len(root_added)==len(rr_root)
            assert read_image(bridge_image)=={
                'NEW.BIN':root_payload,'SPARE.BIN':b'I'*B}
            if root_kind!='rr-only':
                # The sorted new record precedes the original Joliet alias.
                dot_bytes=len(iso_record(341,B,2,b'\x00'))+len(iso_record(341,B,2,b'\x01'))
                p=341*B+dot_bytes
                n=root_added[p]
                assert root_added[p+33:p+33+root_added[p+32]]=='NEW.BIN;1'.encode('utf-16-be')
                lba,size=struct.unpack_from('<I',root_added,p+2)[0],struct.unpack_from('<I',root_added,p+10)[0]
                assert root_added[lba*B:lba*B+size]==root_payload
                assert root_added[p+n:p+n+len(jroot)-dot_bytes]==jroot[dot_bytes:]
            restored=bytearray(root_added[:256*B])
            restored[20*B:21*B]=rr_root[20*B:21*B]
            assert restored==rr_root[:256*B]
            assert root_added[560*B:562*B]==rr_root[560*B:562*B]
            assert root_added[563*B:564*B]==rr_root[563*B:564*B]
            assert root_added[575*B:]==rr_root[575*B:]
            assert struct.unpack_from('<I',root_added,lvid+80)[0]==(
                len(initial_root)-1-(len(root_payload)+B-1)//B)
            added_out=root/f'rr-root-added-{root_kind}-{table_allocator}'
            run(inspector,bridge_image,'--extract',added_out)
            assert (added_out/'NEW.BIN').read_bytes()==root_payload
            assert (added_out/'rr-spare').read_bytes()==b'I'*B

            # Fragmentation is forced by free runs smaller than the
            # five-sector payload. A separate four-sector run can hold
            # both endian path tables in both optical views.
            rr_fragmented=bytearray(rr_root)
            rr_fragment_free=set_free(rr_fragmented,[(64,4),(72,3),(80,3),(88,3),
                                                     (96,4),(104,4),(112,4)])
            rr_fragment_payload=b''.join(bytes([65+i])*B for i in range(4))+b'RRIP END'
            rr_fragment_source=root/'rr-fragment-source.bin'
            rr_fragment_source.write_bytes(rr_fragment_payload)
            bridge_image.write_bytes(rr_fragmented)
            result=run(editor,bridge_image,'batchcancelstagedfixed',
                       'add','FRAG.BIN',rr_fragment_source,success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==rr_fragmented
            run(editor,bridge_image,'add','FRAG.BIN',rr_fragment_source)
            rr_frag_added=bridge_image.read_bytes()
            assert len(rr_frag_added)==len(rr_fragmented)
            assert read_image(bridge_image)=={
                'FRAG.BIN':rr_fragment_payload,'SPARE.BIN':b'I'*B}
            # Independently read both on-disc record chains, including
            # both-endian extent fields and the final partial sector.
            previous_sections=None
            for view,vd_lba in ((0,16),(1,18)):
                if view and root_kind=='rr-only':continue
                root_lba=struct.unpack_from('<I',rr_frag_added,vd_lba*B+158)[0]
                root_bytes=struct.unpack_from('<I',rr_frag_added,vd_lba*B+166)[0]
                start=root_lba*B
                ident='FRAG.BIN;1'.encode('utf-16-be' if view else 'ascii')
                sections=[]
                pos=0
                while pos<root_bytes:
                    at=start+pos
                    n=rr_frag_added[at]
                    if not n:
                        pos=(pos//B+1)*B
                        continue
                    assert n>=34 and pos%B+n<=B
                    if rr_frag_added[at+33:at+33+rr_frag_added[at+32]]==ident:
                        lba=struct.unpack_from('<I',rr_frag_added,at+2)[0]
                        size=struct.unpack_from('<I',rr_frag_added,at+10)[0]
                        assert struct.unpack_from('>I',rr_frag_added,at+6)[0]==lba
                        assert struct.unpack_from('>I',rr_frag_added,at+14)[0]==size
                        sections.append((lba,size,bool(rr_frag_added[at+25]&128)))
                    pos+=n
                assert len(sections)>1
                assert all(more and size%B==0 for _,size,more in sections[:-1])
                assert not sections[-1][2]
                assert any(a[0]*B+a[1]!=b[0]*B for a,b in zip(sections,sections[1:]))
                assert b''.join(rr_frag_added[lba*B:lba*B+size]
                                for lba,size,_ in sections)==rr_fragment_payload
                if previous_sections is not None:assert sections==previous_sections
                previous_sections=sections
            assert struct.unpack_from('<I',rr_frag_added,lvid+80)[0]==(
                len(rr_fragment_free)-6-(2 if root_kind=='rr-only' else 4))
            assert rr_frag_added[560*B:562*B]==rr_fragmented[560*B:562*B]
            assert rr_frag_added[563*B:564*B]==rr_fragmented[563*B:564*B]
            assert rr_frag_added[575*B:]==rr_fragmented[575*B:]
            assert rr_frag_added[:16*B]==rr_fragmented[:16*B]
            rr_frag_out=root/f'rr-fragmented-add-{root_kind}-{table_allocator}'
            run(inspector,bridge_image,'--extract',rr_frag_out)
            assert (rr_frag_out/'FRAG.BIN').read_bytes()==rr_fragment_payload
            assert (rr_frag_out/'rr-spare').read_bytes()==b'I'*B
            # Delete a different file first. The untouched Level-3
            # chain must survive byte-for-byte, including each section.
            run(editor,bridge_image,'delete','rr-spare')
            rr_frag_kept=bridge_image.read_bytes()
            assert rr_frag_kept[:16*B]==rr_frag_added[:16*B]
            assert rr_frag_kept[575*B:]==rr_frag_added[575*B:]
            assert read_image(bridge_image)=={'FRAG.BIN':rr_fragment_payload}
            rr_kept_out=root/f'rr-fragmented-kept-{root_kind}-{table_allocator}'
            run(inspector,bridge_image,'--extract',rr_kept_out)
            assert (rr_kept_out/'FRAG.BIN').read_bytes()==rr_fragment_payload
            for lba,size,_ in previous_sections:
                span=(size+B-1)//B*B
                assert rr_frag_kept[lba*B:lba*B+span]==rr_frag_added[lba*B:lba*B+span]

            # Restore the original two-file image. Unlink all
            # continuation records and reclaim the FE and payload,
            # while retaining their original optical payload bytes.
            bridge_image.write_bytes(rr_frag_added)
            result=run(editor,bridge_image,'batchcancelstagedfixed',
                       'delete','FRAG.BIN',success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==rr_frag_added
            run(editor,bridge_image,'delete','FRAG.BIN')
            rr_frag_deleted=bridge_image.read_bytes()
            assert len(rr_frag_deleted)==len(rr_frag_added)
            assert read_image(bridge_image)=={'SPARE.BIN':b'I'*B}
            assert struct.unpack_from('<I',rr_frag_deleted,lvid+80)[0]==(
                struct.unpack_from('<I',rr_frag_added,lvid+80)[0]+6)
            for lba,size,_ in previous_sections:
                span=(size+B-1)//B*B
                assert rr_frag_deleted[lba*B:lba*B+span]==rr_frag_added[lba*B:lba*B+span]
            for view,vd_lba in ((0,16),(1,18)):
                if view and root_kind=='rr-only':continue
                root_lba=struct.unpack_from('<I',rr_frag_deleted,vd_lba*B+158)[0]
                root_bytes=struct.unpack_from('<I',rr_frag_deleted,vd_lba*B+166)[0]
                root_start=root_lba*B
                ident='FRAG.BIN;1'.encode('utf-16-be' if view else 'ascii')
                pos=0
                while pos<root_bytes:
                    at=root_start+pos
                    n=rr_frag_deleted[at]
                    if not n:
                        pos=(pos//B+1)*B
                        continue
                    assert n>=34 and pos%B+n<=B
                    assert rr_frag_deleted[at+33:at+33+rr_frag_deleted[at+32]]!=ident
                    assert not rr_frag_deleted[at+25]&128
                    pos+=n
                for order,field in (('<',140),('>',148)):
                    old_lba=struct.unpack_from(order+'I',rr_frag_added,vd_lba*B+field)[0]
                    table_size=struct.unpack_from('<I',rr_frag_added,vd_lba*B+132)[0]
                    table_span=(table_size+B-1)//B*B
                    assert rr_frag_deleted[old_lba*B:old_lba*B+table_span]==rr_frag_added[old_lba*B:old_lba*B+table_span]
            assert rr_frag_deleted[563*B:564*B]==rr_frag_added[563*B:564*B]
            assert rr_frag_deleted[575*B:]==rr_frag_added[575*B:]
            assert rr_frag_deleted[:16*B]==rr_frag_added[:16*B]
            rr_deleted_out=root/f'rr-fragmented-delete-{root_kind}-{table_allocator}'
            run(inspector,bridge_image,'--extract',rr_deleted_out)
            assert not (rr_deleted_out/'FRAG.BIN').exists()
            assert (rr_deleted_out/'rr-spare').read_bytes()==b'I'*B

            # Replace the old chain with a newly allocated fragmented
            # chain or a single short record. Keep old payload bytes
            # and every nonmapping byte of the original RRIP record.
            for rr_replacement in (b'R'*B+b'S'*B+b'T'*B+b'U'*B+b'NEW END',
                                   b'SHORT RRIP REPLACEMENT'):
                bridge_image.write_bytes(rr_frag_added)
                rr_fragment_source.write_bytes(rr_replacement)
                result=run(editor,bridge_image,'batchcancelstagedfixed',
                           'add','FRAG.BIN',rr_fragment_source,success=False)
                assert result.returncode==3,(result.stdout,result.stderr)
                assert bridge_image.read_bytes()==rr_frag_added
                run(editor,bridge_image,'add','FRAG.BIN',rr_fragment_source)
                rr_frag_replaced=bridge_image.read_bytes()
                assert len(rr_frag_replaced)==len(rr_frag_added)
                assert read_image(bridge_image)=={
                    'FRAG.BIN':rr_replacement,'SPARE.BIN':b'I'*B}
                assert struct.unpack_from('<I',rr_frag_replaced,lvid+80)[0]==(
                    struct.unpack_from('<I',rr_frag_added,lvid+80)[0]+5-
                    (len(rr_replacement)+B-1)//B)
                for lba,size,_ in previous_sections:
                    span=(size+B-1)//B*B
                    assert rr_frag_replaced[lba*B:lba*B+span]==rr_frag_added[lba*B:lba*B+span]
                for view,vd_lba in ((0,16),(1,18)):
                    if view and root_kind=='rr-only':continue
                    ident='FRAG.BIN;1'.encode('utf-16-be' if view else 'ascii')
                    def chain(data):
                        root_lba=struct.unpack_from('<I',data,vd_lba*B+158)[0]
                        root_bytes=struct.unpack_from('<I',data,vd_lba*B+166)[0]
                        root_start=root_lba*B
                        pos=0;records=[]
                        while pos<root_bytes:
                            at=root_start+pos;n=data[at]
                            if not n:
                                pos=(pos//B+1)*B
                                continue
                            assert n>=34 and pos%B+n<=B
                            rec=data[at:at+n]
                            if rec[33:33+rec[32]]==ident:records.append(rec)
                            pos+=n
                        return records
                    original=chain(rr_frag_added)
                    replaced=chain(rr_frag_replaced)
                    assert len(original)>1 and replaced
                    assert (len(replaced)>1)==(len(rr_replacement)>B)
                    actual=b''
                    for idx,rec in enumerate(replaced):
                        lba=struct.unpack_from('<I',rec,2)[0]
                        size=struct.unpack_from('<I',rec,10)[0]
                        assert struct.unpack_from('>I',rec,6)[0]==lba
                        assert struct.unpack_from('>I',rec,14)[0]==size
                        assert bool(rec[25]&128)==(idx+1<len(replaced))
                        assert all(lba!=old_lba for old_lba,_,_ in previous_sections)
                        normalized=bytearray(rec)
                        normalized[2:18]=original[0][2:18]
                        normalized[25]=original[0][25]
                        assert normalized==original[0]
                        actual+=rr_frag_replaced[lba*B:lba*B+size]
                    assert actual==rr_replacement
                assert rr_frag_replaced[563*B:564*B]==rr_frag_added[563*B:564*B]
                assert rr_frag_replaced[575*B:]==rr_frag_added[575*B:]
                assert rr_frag_replaced[:16*B]==rr_frag_added[:16*B]
                rr_replaced_out=root/f'rr-fragmented-replace-{root_kind}-{table_allocator}-{len(rr_replacement)}'
                run(inspector,bridge_image,'--extract',rr_replaced_out)
                assert (rr_replaced_out/'FRAG.BIN').read_bytes()==rr_replacement
                assert (rr_replaced_out/'rr-spare').read_bytes()==b'I'*B

            # Repeated replacement without resetting the allocation map.
            # Every edit must retain the current path tables, return all
            # previous payload blocks to the map, and reuse old blocks
            # in subsequent transactions instead of leaking capacity.
            bridge_image.write_bytes(rr_frag_added)
            rr_cycle_before=rr_frag_added
            rr_cycle_sections=[(loc,length) for loc,length,_ in previous_sections]
            rr_cycle_free=struct.unpack_from('<I',rr_cycle_before,lvid+80)[0]
            rr_retired=set()
            rr_reused=False
            def rr_cycle_blocks(sections):
                return {loc+i for loc,length in sections
                        for i in range((length+B-1)//B)}
            for rr_cycle in range(6):
                rr_cycle_payload=bytes([97+rr_cycle])*len(rr_fragment_payload)
                rr_fragment_source.write_bytes(rr_cycle_payload)
                run(editor,bridge_image,'add','FRAG.BIN',rr_fragment_source)
                rr_cycle_after=bridge_image.read_bytes()
                assert len(rr_cycle_after)==len(rr_cycle_before)
                assert struct.unpack_from('<I',rr_cycle_after,lvid+80)[0]==rr_cycle_free
                assert read_image(bridge_image)=={
                    'FRAG.BIN':rr_cycle_payload,'SPARE.BIN':b'I'*B}
                assert rr_cycle_after[:16*B]==rr_cycle_before[:16*B]
                assert rr_cycle_after[563*B:564*B]==rr_cycle_before[563*B:564*B]
                assert rr_cycle_after[575*B:]==rr_cycle_before[575*B:]
                rr_cycle_new=None
                for view,vd_lba in ((0,16),(1,18)):
                    if view and root_kind=='rr-only':continue
                    # Descriptor includes the complete path-table pointers
                    # and root mapping. All must stay unchanged.
                    assert rr_cycle_after[vd_lba*B:(vd_lba+1)*B]==rr_cycle_before[vd_lba*B:(vd_lba+1)*B]
                    rr_cycle_root=struct.unpack_from('<I',rr_cycle_after,vd_lba*B+158)[0]
                    rr_cycle_root_len=struct.unpack_from('<I',rr_cycle_after,vd_lba*B+166)[0]
                    rr_cycle_id='FRAG.BIN;1'.encode('utf-16-be' if view else 'ascii')
                    rr_cycle_pos=0;rr_cycle_view=[]
                    while rr_cycle_pos<rr_cycle_root_len:
                        rr_cycle_at=rr_cycle_root*B+rr_cycle_pos
                        rr_cycle_n=rr_cycle_after[rr_cycle_at]
                        if not rr_cycle_n:
                            rr_cycle_pos=(rr_cycle_pos//B+1)*B
                            continue
                        assert rr_cycle_n>=34 and rr_cycle_pos%B+rr_cycle_n<=B
                        rr_cycle_rec=rr_cycle_after[rr_cycle_at:rr_cycle_at+rr_cycle_n]
                        if rr_cycle_rec[33:33+rr_cycle_rec[32]]==rr_cycle_id:
                            rr_cycle_view.append((struct.unpack_from('<I',rr_cycle_rec,2)[0],
                                                  struct.unpack_from('<I',rr_cycle_rec,10)[0]))
                        rr_cycle_pos+=rr_cycle_n
                    assert len(rr_cycle_view)>1
                    if rr_cycle_new is not None:assert rr_cycle_new==rr_cycle_view
                    rr_cycle_new=rr_cycle_view
                    for endian,field in (('<',140),('>',148)):
                        rr_cycle_table=struct.unpack_from(endian+'I',rr_cycle_before,vd_lba*B+field)[0]
                        rr_cycle_table_len=struct.unpack_from('<I',rr_cycle_before,vd_lba*B+132)[0]
                        rr_cycle_table_span=(rr_cycle_table_len+B-1)//B*B
                        rr_cycle_start=rr_cycle_table*B
                        assert rr_cycle_after[rr_cycle_start:rr_cycle_start+rr_cycle_table_span]==rr_cycle_before[rr_cycle_start:rr_cycle_start+rr_cycle_table_span]
                rr_cycle_old_blocks=rr_cycle_blocks(rr_cycle_sections)
                rr_cycle_new_blocks=rr_cycle_blocks(rr_cycle_new)
                assert rr_cycle_old_blocks.isdisjoint(rr_cycle_new_blocks)
                assert len(rr_cycle_new_blocks)==5
                for rr_cycle_loc in rr_cycle_old_blocks:
                    assert rr_cycle_after[rr_cycle_loc*B:(rr_cycle_loc+1)*B]==rr_cycle_before[rr_cycle_loc*B:(rr_cycle_loc+1)*B]
                if rr_retired & rr_cycle_new_blocks:rr_reused=True
                rr_retired.update(rr_cycle_old_blocks)
                rr_cycle_sections=rr_cycle_new
                rr_cycle_before=rr_cycle_after
            assert rr_reused,"retired shared payload blocks were never reused"
            rr_cycle_out=root/f'rr-level3-reused-{root_kind}-{table_allocator}'
            run(inspector,bridge_image,'--extract',rr_cycle_out)
            assert (rr_cycle_out/'FRAG.BIN').read_bytes()==rr_cycle_payload

            if root_kind in ('mbr','gpt'):
                # An independently addressed partition may overlap
                # the first Level-3 section. Reject both reclamation
                # and replacement, even for a single 512-byte overlap.
                aliased_lba=previous_sections[0][0]
                aliased_base=bytearray(rr_frag_added[:-9*B] if root_kind=='gpt'
                                       else rr_frag_added)
                rr_frag_aliased=partition_envelope(aliased_base,root_kind,aliased_lba)
                assert len(rr_frag_aliased)==len(rr_frag_added)
                bridge_image.write_bytes(rr_frag_aliased)
                run(editor,bridge_image,'delete','FRAG.BIN',success=False)
                assert bridge_image.read_bytes()==rr_frag_aliased
                run(editor,bridge_image,'add','FRAG.BIN',rr_fragment_source,success=False)
                assert bridge_image.read_bytes()==rr_frag_aliased
                if root_kind=='gpt':
                    damaged=bytearray(rr_frag_added)
                    damaged[-512+16]^=1
                    bridge_image.write_bytes(damaged)
                    run(editor,bridge_image,'delete','FRAG.BIN',success=False)
                    assert bridge_image.read_bytes()==damaged

            # An existing Level-3 image can accept both additions-only
            # and a mixed delete/replace/F5/F7 transaction. Give this
            # independent fixture a fresh set of known unused blocks.
            # No free run is large enough for the new 13-sector file.
            rr_l3_new_source=root/'rr-l3-new-source.bin'
            rr_l3_new_payload=b''.join(bytes([32+i])*B for i in range(12))+b'LAST'
            rr_l3_new_source.write_bytes(rr_l3_new_payload)
            rr_l3_short_source=root/'rr-l3-short-source.bin'
            rr_l3_short_payload=b'REPLACED LEVEL THREE'
            rr_l3_short_source.write_bytes(rr_l3_short_payload)
            for rr_l3_mixed in (False,True):
                rr_l3_before=bytearray(rr_frag_added)
                set_free(rr_l3_before,[(128,12),(144,4),(152,4),(160,4),
                                       (168,4),(176,4),(184,4)])
                bridge_image.write_bytes(rr_l3_before)
                rr_l3_path='EXTRA/NEW.BIN' if rr_l3_mixed else 'NEW.BIN'
                rr_l3_args=['add',rr_l3_path,rr_l3_new_source]
                rr_l3_expected={'FRAG.BIN':rr_fragment_payload,
                                'SPARE.BIN':b'I'*B,rr_l3_path:rr_l3_new_payload}
                if rr_l3_mixed:
                    rr_l3_args+=['delete','rr-spare','add','FRAG.BIN',
                                 rr_l3_short_source,'mkdir','EXTRA']
                    del rr_l3_expected['SPARE.BIN']
                    rr_l3_expected['FRAG.BIN']=rr_l3_short_payload
                    rr_l3_expected['EXTRA/']=None
                result=run(editor,bridge_image,'batchcancelstagedfixed',
                           *rr_l3_args,success=False)
                assert result.returncode==3,(result.stdout,result.stderr)
                assert bridge_image.read_bytes()==rr_l3_before
                run(editor,bridge_image,'batch',*rr_l3_args)
                rr_l3_after=bridge_image.read_bytes()
                assert len(rr_l3_after)==len(rr_l3_before)
                assert read_image(bridge_image)==rr_l3_expected
                assert rr_l3_after[:16*B]==rr_l3_before[:16*B]
                assert rr_l3_after[563*B:564*B]==rr_l3_before[563*B:564*B]
                assert rr_l3_after[575*B:]==rr_l3_before[575*B:]
                for lba,size,_ in previous_sections:
                    span=(size+B-1)//B*B
                    assert rr_l3_after[lba*B:lba*B+span]==rr_l3_before[lba*B:lba*B+span]
                rr_l3_sections=None
                for view,vd_lba in ((0,16),(1,18)):
                    if view and root_kind=='rr-only':continue
                    encoding='utf-16-be' if view else 'ascii'
                    def rr_l3_records(data,lba,length):
                        result=[]
                        pos=0
                        while pos<length:
                            at=lba*B+pos
                            n=data[at]
                            if not n:
                                pos=(pos//B+1)*B
                                continue
                            assert n>=34 and pos%B+n<=B
                            result.append(data[at:at+n])
                            pos+=n
                        return result
                    rr_l3_root=struct.unpack_from('<I',rr_l3_after,vd_lba*B+158)[0]
                    rr_l3_root_bytes=struct.unpack_from('<I',rr_l3_after,vd_lba*B+166)[0]
                    rr_l3_entries=rr_l3_records(rr_l3_after,rr_l3_root,rr_l3_root_bytes)
                    if rr_l3_mixed:
                        rr_l3_dir=[rec for rec in rr_l3_entries
                                   if rec[33:33+rec[32]]=='EXTRA'.encode(encoding)]
                        assert len(rr_l3_dir)==1 and rr_l3_dir[0][25]&2
                        rr_l3_dir_lba=struct.unpack_from('<I',rr_l3_dir[0],2)[0]
                        rr_l3_dir_len=struct.unpack_from('<I',rr_l3_dir[0],10)[0]
                        rr_l3_entries=rr_l3_records(rr_l3_after,rr_l3_dir_lba,rr_l3_dir_len)
                    rr_l3_records_new=[rec for rec in rr_l3_entries
                                       if rec[33:33+rec[32]]=='NEW.BIN;1'.encode(encoding)]
                    assert len(rr_l3_records_new)>1
                    rr_l3_view=[]
                    for idx,rec in enumerate(rr_l3_records_new):
                        loc=struct.unpack_from('<I',rec,2)[0]
                        length=struct.unpack_from('<I',rec,10)[0]
                        assert struct.unpack_from('>I',rec,6)[0]==loc
                        assert struct.unpack_from('>I',rec,14)[0]==length
                        assert bool(rec[25]&128)==(idx+1<len(rr_l3_records_new))
                        rr_l3_view.append((loc,length))
                    assert b''.join(rr_l3_after[loc*B:loc*B+length]
                                    for loc,length in rr_l3_view)==rr_l3_new_payload
                    if rr_l3_sections is not None:assert rr_l3_sections==rr_l3_view
                    rr_l3_sections=rr_l3_view
                rr_l3_out=root/f'rr-level3-mixed-{root_kind}-{table_allocator}-{rr_l3_mixed}'
                run(inspector,bridge_image,'--extract',rr_l3_out)
                assert (rr_l3_out/rr_l3_path).read_bytes()==rr_l3_new_payload
                assert (rr_l3_out/'FRAG.BIN').read_bytes()==rr_l3_expected['FRAG.BIN']
                assert (rr_l3_out/'rr-spare').exists()!=rr_l3_mixed

            # The mixed fixture now has a single-record root file and
            # a directory containing an external Level-3 chain. Exercise
            # recursive removal alone, with replacement of a survivor,
            # and with replacement plus a newly created sibling tree.
            rr_l3_tree_before=bytearray(rr_l3_after)
            # Reserve enough fresh, disjoint space for the worst case:
            # 13 payload sectors, sibling F5/F7 metadata and both endian
            # path tables for both optical views. Retired sectors cannot
            # be reused inside the same transaction. Keep every free run
            # smaller than 13 sectors to force a fragmented replacement.
            set_free(rr_l3_tree_before,[(192,4),(200,8),(210,4),(216,4),
                                        (224,4),(232,4),(240,4)])
            # Keep a separate true exhaustion case: no complete staging
            # plan can fit and the original image must remain byte-identical.
            rr_l3_exhausted=bytearray(rr_l3_after)
            set_free(rr_l3_exhausted,[(240,1)])
            bridge_image.write_bytes(rr_l3_exhausted)
            run(editor,bridge_image,'batch','delete','EXTRA','delete','EXTRA/NEW.BIN',
                'add','FRAG.BIN',rr_l3_new_source,success=False)
            assert bridge_image.read_bytes()==rr_l3_exhausted
            for tree_mode in ('delete','replace','mixed'):
                bridge_image.write_bytes(rr_l3_tree_before)
                rr_l3_tree_args=['delete','EXTRA','delete','EXTRA/NEW.BIN']
                rr_l3_tree_expected={'FRAG.BIN':rr_l3_short_payload}
                if tree_mode!='delete':
                    rr_l3_tree_args+=['add','FRAG.BIN',rr_l3_new_source]
                    rr_l3_tree_expected['FRAG.BIN']=rr_l3_new_payload
                if tree_mode=='mixed':
                    rr_l3_tree_args+=['mkdir','NEXT','add','NEXT/FILE.BIN',rr_l3_short_source]
                    rr_l3_tree_expected.update({'NEXT/':None,'NEXT/FILE.BIN':rr_l3_short_payload})
                result=run(editor,bridge_image,'batchcancelstagedfixed',
                           *rr_l3_tree_args,success=False)
                assert result.returncode==3,(root_kind,table_allocator,tree_mode,
                                             result.stdout,result.stderr)
                assert bridge_image.read_bytes()==rr_l3_tree_before
                run(editor,bridge_image,'batch',*rr_l3_tree_args)
                rr_l3_tree_after=bridge_image.read_bytes()
                assert len(rr_l3_tree_after)==len(rr_l3_tree_before)
                assert read_image(bridge_image)==rr_l3_tree_expected
                assert rr_l3_tree_after[:16*B]==rr_l3_tree_before[:16*B]
                assert rr_l3_tree_after[563*B:564*B]==rr_l3_tree_before[563*B:564*B]
                assert rr_l3_tree_after[575*B:]==rr_l3_tree_before[575*B:]
                for loc,length in rr_l3_sections:
                    span=(length+B-1)//B*B
                    assert rr_l3_tree_after[loc*B:loc*B+span]==rr_l3_tree_before[loc*B:loc*B+span]
                for view,vd_lba in ((0,16),(1,18)):
                    if view and root_kind=='rr-only':continue
                    encoding='utf-16-be' if view else 'ascii'
                    old_root_lba=struct.unpack_from('<I',rr_l3_tree_before,vd_lba*B+158)[0]
                    old_root_len=struct.unpack_from('<I',rr_l3_tree_before,vd_lba*B+166)[0]
                    old_entries=rr_l3_records(rr_l3_tree_before,old_root_lba,old_root_len)
                    old_extra=[rec for rec in old_entries
                               if rec[33:33+rec[32]]=='EXTRA'.encode(encoding)]
                    assert len(old_extra)==1 and old_extra[0][25]&2
                    extra_lba=struct.unpack_from('<I',old_extra[0],2)[0]
                    extra_len=struct.unpack_from('<I',old_extra[0],10)[0]
                    assert rr_l3_tree_after[extra_lba*B:extra_lba*B+extra_len]==rr_l3_tree_before[extra_lba*B:extra_lba*B+extra_len]
                    new_root_lba=struct.unpack_from('<I',rr_l3_tree_after,vd_lba*B+158)[0]
                    new_root_len=struct.unpack_from('<I',rr_l3_tree_after,vd_lba*B+166)[0]
                    new_entries=rr_l3_records(rr_l3_tree_after,new_root_lba,new_root_len)
                    assert all(rec[33:33+rec[32]]!='EXTRA'.encode(encoding) for rec in new_entries)
                    for endian,field in (('<',140),('>',148)):
                        size=struct.unpack_from('<I',rr_l3_tree_after,vd_lba*B+132)[0]
                        table_lba=struct.unpack_from(endian+'I',rr_l3_tree_after,vd_lba*B+field)[0]
                        table=rr_l3_tree_after[table_lba*B:table_lba*B+size]
                        pos=0;names=[]
                        while pos<size:
                            n=table[pos]
                            assert n and pos+8+n+(n%2)<=size
                            names.append(table[pos+8:pos+8+n])
                            pos+=8+n+(n%2)
                        assert names==([b'\x00','NEXT'.encode(encoding)] if tree_mode=='mixed' else [b'\x00'])
                rr_l3_tree_out=root/f'rr-level3-tree-delete-{root_kind}-{table_allocator}-{tree_mode}'
                run(inspector,bridge_image,'--extract',rr_l3_tree_out)
                assert not (rr_l3_tree_out/'EXTRA').exists()
                assert (rr_l3_tree_out/'FRAG.BIN').read_bytes()==rr_l3_tree_expected['FRAG.BIN']
                if tree_mode=='mixed':
                    assert (rr_l3_tree_out/'NEXT'/'FILE.BIN').read_bytes()==rr_l3_short_payload
            bridge_image.write_bytes(rr_l3_tree_before)
            run(editor,bridge_image,'batch','delete','EXTRA','add','EXTRA/BAD.BIN',
                rr_l3_short_source,success=False)
            assert bridge_image.read_bytes()==rr_l3_tree_before

            # One transaction creates multiple shared records. Input
            # order is intentionally opposite to identifier order.
            first=root/'rr-root-first.bin'
            second=root/'rr-root-second.bin'
            first.write_bytes(b'A'*31)
            second.write_bytes(b'Z'*(B+23))
            batch_args=['add','ZZ.BIN',second,'add','AA.BIN',first]
            bridge_image.write_bytes(rr_root)
            result=run(editor,bridge_image,'batchcancelstagedfixed',
                       *batch_args,success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==rr_root
            run(editor,bridge_image,'batch',*batch_args)
            batch_added=bridge_image.read_bytes()
            assert len(batch_added)==len(rr_root)
            assert read_image(bridge_image)=={
                'AA.BIN':first.read_bytes(),'SPARE.BIN':b'I'*B,'ZZ.BIN':second.read_bytes()}
            assert struct.unpack_from('<I',batch_added,lvid+80)[0]==len(initial_root)-5
            assert batch_added[560*B:562*B]==rr_root[560*B:562*B]
            assert batch_added[563*B:564*B]==rr_root[563*B:564*B]
            assert batch_added[575*B:]==rr_root[575*B:]
            batch_out=root/f'rr-root-batch-{root_kind}-{table_allocator}'
            run(inspector,bridge_image,'--extract',batch_out)
            assert (batch_out/'AA.BIN').read_bytes()==first.read_bytes()
            assert (batch_out/'ZZ.BIN').read_bytes()==second.read_bytes()
            assert (batch_out/'rr-spare').read_bytes()==b'I'*B

            # Mirror one existing empty directory in UDF, RRIP, primary
            # and Joliet. A mixed root/nested addition must preserve its
            # directory record, dot entries, and every unrelated sector.
            nested_root=bytearray(rr_root)
            nested_root_records=dot+iso_record(20,B,2,b'\x01')
            nested_root_records+=iso_record(342,B,2,b'SHARED')+rr_record
            nested_root[20*B:21*B]=bytes(B)
            nested_root[20*B:20*B+len(nested_root_records)]=nested_root_records
            child_records=iso_record(342,B,2,b'\x00')+iso_record(20,B,2,b'\x01')
            nested_root[342*B:343*B]=bytes(B)
            nested_root[342*B:342*B+len(child_records)]=child_records
            if root_kind!='rr-only':
                nested_jroot=iso_record(341,B,2,b'\x00')+iso_record(341,B,2,b'\x01')
                nested_jroot+=iso_record(343,B,2,'SHARED'.encode('utf-16-be'))
                nested_jroot+=iso_record(560,B,0,'joliet-spare;1'.encode('utf-16-be'))
                nested_root[341*B:342*B]=bytes(B)
                nested_root[341*B:341*B+len(nested_jroot)]=nested_jroot
                jchild_records=iso_record(343,B,2,b'\x00')+iso_record(341,B,2,b'\x01')
                nested_root[343*B:344*B]=bytes(B)
                nested_root[343*B:343*B+len(jchild_records)]=jchild_records
            directory_fid=fid(302,'SHARED',directory=True)
            update_tag(directory_fid,0,len(directory_fid),1)
            globals()['fe'](nested_root,301,shared_rr_fid+directory_fid,directory=True)
            globals()['fe'](nested_root,302,b'',directory=True)
            update_tag(nested_root,302*B,176,2)
            nested_free=set_free(nested_root,[(18,14)])
            bridge_image.write_bytes(nested_root)
            nested_args=['add','SHARED/ZZ.BIN',second,'add','AA.BIN',first]
            result=run(editor,bridge_image,'batchcancelstagedfixed',
                       *nested_args,success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==nested_root
            run(editor,bridge_image,'batch',*nested_args)
            nested_added=bridge_image.read_bytes()
            assert len(nested_added)==len(nested_root)
            assert read_image(bridge_image)=={
                'AA.BIN':first.read_bytes(),'SPARE.BIN':b'I'*B,
                'SHARED/':None,'SHARED/ZZ.BIN':second.read_bytes()}
            assert nested_added[342*B:342*B+len(child_records)]==child_records
            if root_kind!='rr-only':
                assert nested_added[343*B:343*B+len(jchild_records)]==jchild_records
                p=343*B+len(jchild_records)
                assert nested_added[p+33:p+33+nested_added[p+32]]=='ZZ.BIN;1'.encode('utf-16-be')
            assert struct.unpack_from('<I',nested_added,lvid+80)[0]==len(nested_free)-5
            assert nested_added[560*B:562*B]==nested_root[560*B:562*B]
            assert nested_added[563*B:564*B]==nested_root[563*B:564*B]
            assert nested_added[575*B:]==nested_root[575*B:]
            nested_out=root/f'rr-nested-batch-{root_kind}-{table_allocator}'
            run(inspector,bridge_image,'--extract',nested_out)
            assert (nested_out/'AA.BIN').read_bytes()==first.read_bytes()
            assert (nested_out/'SHARED'/'ZZ.BIN').read_bytes()==second.read_bytes()
            assert (nested_out/'rr-spare').read_bytes()==b'I'*B

            # Root F7 requires unmapped sectors for the optical directory
            # and fresh little/big endian path tables. Preserve the old
            # path table bytes and validate the new topology independently.
            mkdir_root=bytearray(rr_root)
            for view,vd_lba,root_lba in ((0,16,20),(1,18,341)):
                if view and root_kind=='rr-only':continue
                table_lba=28+2*view
                both(mkdir_root,vd_lba*B+132,10)
                p32(mkdir_root,vd_lba*B+140,table_lba)
                struct.pack_into('>I',mkdir_root,vd_lba*B+148,table_lba+1)
                for big in (False,True):
                    table=bytearray(10);table[0]=1
                    struct.pack_into('>IH' if big else '<IH',table,2,root_lba,1)
                    at=(table_lba+int(big))*B
                    mkdir_root[at:at+B]=bytes(B)
                    mkdir_root[at:at+10]=table
            mkdir_free=set_free(mkdir_root,[(18,14),(48,32)])
            bridge_image.write_bytes(mkdir_root)
            result=run(editor,bridge_image,'batchcancelstagedfixed',
                       'mkdir','NEW_DIR',success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==mkdir_root
            run(editor,bridge_image,'mkdir','NEW_DIR')
            created_dir=bridge_image.read_bytes()
            assert len(created_dir)==len(mkdir_root)
            assert read_image(bridge_image)=={'NEW_DIR/':None,'SPARE.BIN':b'I'*B}
            assert created_dir[28*B:32*B]==mkdir_root[28*B:32*B]
            for view,vd_lba,root_lba in ((0,16,20),(1,18,341)):
                if view and root_kind=='rr-only':continue
                size=struct.unpack_from('<I',created_dir,vd_lba*B+132)[0]
                assert size==(32 if view else 26)
                assert struct.unpack_from('>I',created_dir,vd_lba*B+136)[0]==size
                for big,field in ((False,140),(True,148)):
                    fmt='>' if big else '<'
                    table_lba=struct.unpack_from(fmt+'I',created_dir,vd_lba*B+field)[0]
                    table=created_dir[table_lba*B:table_lba*B+size]
                    assert table[:2]==b'\x01\x00'
                    assert struct.unpack_from(fmt+'IH',table,2)==(root_lba,1)
                    ident='NEW_DIR'.encode('utf-16-be' if view else 'ascii')
                    assert table[10]==len(ident)
                    assert table[18:18+len(ident)]==ident
                    child_lba,parent_number=struct.unpack_from(fmt+'IH',table,12)
                    assert parent_number==1
                    child=created_dir[child_lba*B:(child_lba+1)*B]
                    assert struct.unpack_from('<I',child,2)[0]==child_lba
                    assert struct.unpack_from('<I',child,child[0]+2)[0]==root_lba
            assert struct.unpack_from('<I',created_dir,lvid+80)[0]==(
                len(mkdir_free)-(3 if root_kind=='rr-only' else 6)-1)
            assert created_dir[560*B:562*B]==mkdir_root[560*B:562*B]
            assert created_dir[563*B:564*B]==mkdir_root[563*B:564*B]
            assert created_dir[575*B:]==mkdir_root[575*B:]
            mkdir_out=root/f'rr-shared-mkdir-{root_kind}-{table_allocator}'
            run(inspector,bridge_image,'--extract',mkdir_out)
            assert (mkdir_out/'NEW_DIR').is_dir()
            run(editor,bridge_image,'add','NEW_DIR/AA.BIN',first)
            assert read_image(bridge_image)['NEW_DIR/AA.BIN']==first.read_bytes()

            # Nested F7 below a leaf with an existing file. Its incoming
            # primary PX and '.' count become three; the root's count is
            # unchanged and both new path tables use parent number two.
            before_nested_dir=bridge_image.read_bytes()
            free_nested=struct.unpack_from('<I',before_nested_dir,lvid+80)[0]
            result=run(editor,bridge_image,'batchcancelstagedfixed',
                       'mkdir','NEW_DIR/INNER',success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==before_nested_dir
            run(editor,bridge_image,'mkdir','NEW_DIR/INNER')
            nested_dir=bridge_image.read_bytes()
            assert len(nested_dir)==len(before_nested_dir)
            assert read_image(bridge_image)=={
                'NEW_DIR/':None,'NEW_DIR/AA.BIN':first.read_bytes(),
                'NEW_DIR/INNER/':None,'SPARE.BIN':b'I'*B}
            def px_count(rec):
                at=33+rec[32]+(rec[32]%2==0)
                while at+4<=len(rec) and rec[at]:
                    n=rec[at+2]
                    assert n>=4 and at+n<=len(rec)
                    if rec[at:at+2]==b'PX':
                        count=struct.unpack_from('<I',rec,at+12)[0]
                        assert struct.unpack_from('>I',rec,at+16)[0]==count
                        return count
                    at+=n
                return None
            for view,vd_lba,root_lba in ((0,16,20),(1,18,341)):
                if view and root_kind=='rr-only':continue
                size=struct.unpack_from('<I',nested_dir,vd_lba*B+132)[0]
                assert size==(50 if view else 40)
                for big,field in ((False,140),(True,148)):
                    fmt='>' if big else '<'
                    old_lba=struct.unpack_from(fmt+'I',before_nested_dir,vd_lba*B+field)[0]
                    assert nested_dir[old_lba*B:(old_lba+1)*B]==before_nested_dir[old_lba*B:(old_lba+1)*B]
                    table_lba=struct.unpack_from(fmt+'I',nested_dir,vd_lba*B+field)[0]
                    table=nested_dir[table_lba*B:table_lba*B+size]
                    assert struct.unpack_from(fmt+'IH',table,2)==(root_lba,1)
                    parent_lba,number=struct.unpack_from(fmt+'IH',table,12)
                    assert number==1
                    entry=10+8+table[10]+(table[10]%2)
                    assert table[entry+8:entry+8+table[entry]]=='INNER'.encode('utf-16-be' if view else 'ascii')
                    child_lba,number=struct.unpack_from(fmt+'IH',table,entry+2)
                    assert number==2
                    child=nested_dir[child_lba*B:(child_lba+1)*B]
                    assert struct.unpack_from('<I',child,child[0]+2)[0]==parent_lba
                    if not view:
                        parent=nested_dir[parent_lba*B:(parent_lba+1)*B]
                        assert px_count(parent[:parent[0]])==3
                        root_sector=nested_dir[root_lba*B:(root_lba+1)*B]
                        pos=root_sector[0]+root_sector[root_sector[0]]
                        assert px_count(root_sector[pos:pos+root_sector[pos]])==3
                        assert px_count(child[child[0]:child[0]+child[child[0]]])==3
            assert struct.unpack_from('<I',nested_dir,lvid+80)[0]==(
                free_nested-(3 if root_kind=='rr-only' else 6)-1)
            assert nested_dir[560*B:562*B]==before_nested_dir[560*B:562*B]
            assert nested_dir[563*B:564*B]==before_nested_dir[563*B:564*B]
            assert nested_dir[575*B:]==before_nested_dir[575*B:]
            nested_dir_out=root/f'rr-shared-nested-mkdir-{root_kind}-{table_allocator}'
            run(inspector,bridge_image,'--extract',nested_dir_out)
            assert (nested_dir_out/'NEW_DIR'/'INNER').is_dir()
            assert (nested_dir_out/'NEW_DIR'/'AA.BIN').read_bytes()==first.read_bytes()
            # Add two siblings beneath a parent that already contains
            # a subdirectory. Existing '..' and incoming parent PX
            # counts must increase from three to five.
            siblings=['mkdir','NEW_DIR/ZETA','mkdir','NEW_DIR/ALPHA']
            sibling_free=struct.unpack_from('<I',nested_dir,lvid+80)[0]
            result=run(editor,bridge_image,'batchcancelstagedfixed',
                       *siblings,success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==nested_dir
            run(editor,bridge_image,'batch',*siblings)
            sibling_dir=bridge_image.read_bytes()
            assert len(sibling_dir)==len(nested_dir)
            assert read_image(bridge_image)=={
                'NEW_DIR/':None,'NEW_DIR/AA.BIN':first.read_bytes(),
                'NEW_DIR/INNER/':None,'NEW_DIR/ALPHA/':None,
                'NEW_DIR/ZETA/':None,'SPARE.BIN':b'I'*B}
            for view,vd_lba,root_lba in ((0,16,20),(1,18,341)):
                if view and root_kind=='rr-only':continue
                size=struct.unpack_from('<I',sibling_dir,vd_lba*B+132)[0]
                assert struct.unpack_from('>I',sibling_dir,vd_lba*B+136)[0]==size
                mappings=[]
                for big,field in ((False,140),(True,148)):
                    fmt='>' if big else '<'
                    old_lba=struct.unpack_from(fmt+'I',nested_dir,vd_lba*B+field)[0]
                    assert sibling_dir[old_lba*B:(old_lba+1)*B]==nested_dir[old_lba*B:(old_lba+1)*B]
                    table_lba=struct.unpack_from(fmt+'I',sibling_dir,vd_lba*B+field)[0]
                    table=sibling_dir[table_lba*B:table_lba*B+size]
                    entries=[]
                    p=0
                    while p<len(table):
                        n=table[p]
                        assert n and p+8+n+(n%2)<=len(table)
                        name=table[p+8:p+8+n]
                        lba,number=struct.unpack_from(fmt+'IH',table,p+2)
                        entries.append((name,lba,number))
                        p+=8+n+(n%2)
                    names=[b'\x00']+[v.encode('utf-16-be' if view else 'ascii')
                                      for v in ('NEW_DIR','ALPHA','INNER','ZETA')]
                    assert [v[0] for v in entries]==names
                    assert [v[2] for v in entries]==[1,1,2,2,2]
                    assert entries[0][1]==root_lba
                    mappings.append(entries)
                    if not view:
                        parent_lba=entries[1][1]
                        parent=sibling_dir[parent_lba*B:(parent_lba+1)*B]
                        assert px_count(parent[:parent[0]])==5
                        root_sector=sibling_dir[root_lba*B:(root_lba+1)*B]
                        pos=root_sector[0]+root_sector[root_sector[0]]
                        assert px_count(root_sector[pos:pos+root_sector[pos]])==5
                        for _,lba,_ in entries[2:]:
                            child=sibling_dir[lba*B:(lba+1)*B]
                            assert px_count(child[:child[0]])==2
                            assert px_count(child[child[0]:child[0]+child[child[0]]])==5
                            assert struct.unpack_from('<I',child,child[0]+2)[0]==parent_lba
                assert mappings[0]==mappings[1]
            assert struct.unpack_from('<I',sibling_dir,lvid+80)[0]==(
                sibling_free-(4 if root_kind=='rr-only' else 8)-2)
            assert sibling_dir[560*B:562*B]==nested_dir[560*B:562*B]
            assert sibling_dir[563*B:564*B]==nested_dir[563*B:564*B]
            assert sibling_dir[575*B:]==nested_dir[575*B:]
            sibling_out=root/f'rr-shared-sibling-mkdir-{root_kind}-{table_allocator}'
            run(inspector,bridge_image,'--extract',sibling_out)
            assert (sibling_out/'NEW_DIR'/'ALPHA').is_dir()
            assert (sibling_out/'NEW_DIR'/'ZETA').is_dir()
            assert (sibling_out/'NEW_DIR'/'INNER').is_dir()
            assert (sibling_out/'NEW_DIR'/'AA.BIN').read_bytes()==first.read_bytes()

            # Edit overlapping established parents in one transaction.
            # The root gains AAA and NEW_DIR gains INNER. Their shared
            # primary sectors must contain both independent PX updates.
            bridge_image.write_bytes(created_dir)
            multi_free=struct.unpack_from('<I',created_dir,lvid+80)[0]
            multi_args=['mkdir','NEW_DIR/INNER','mkdir','AAA']
            result=run(editor,bridge_image,'batchcancelstagedfixed',
                       *multi_args,success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==created_dir
            run(editor,bridge_image,'batch',*multi_args)
            multi_dir=bridge_image.read_bytes()
            assert len(multi_dir)==len(created_dir)
            assert read_image(bridge_image)=={
                'AAA/':None,'NEW_DIR/':None,'NEW_DIR/INNER/':None,
                'SPARE.BIN':b'I'*B}
            for view,vd_lba,root_lba in ((0,16,20),(1,18,341)):
                if view and root_kind=='rr-only':continue
                size=struct.unpack_from('<I',multi_dir,vd_lba*B+132)[0]
                assert struct.unpack_from('>I',multi_dir,vd_lba*B+136)[0]==size
                mappings=[]
                for big,field in ((False,140),(True,148)):
                    fmt='>' if big else '<'
                    old_lba=struct.unpack_from(fmt+'I',created_dir,vd_lba*B+field)[0]
                    assert multi_dir[old_lba*B:(old_lba+1)*B]==created_dir[old_lba*B:(old_lba+1)*B]
                    table_lba=struct.unpack_from(fmt+'I',multi_dir,vd_lba*B+field)[0]
                    table=multi_dir[table_lba*B:table_lba*B+size]
                    p=0
                    entries=[]
                    while p<len(table):
                        n=table[p]
                        assert n and p+8+n+(n%2)<=len(table)
                        name=table[p+8:p+8+n]
                        lba,number=struct.unpack_from(fmt+'IH',table,p+2)
                        entries.append((name,lba,number))
                        p+=8+n+(n%2)
                    names=[b'\x00']+[v.encode('utf-16-be' if view else 'ascii')
                                      for v in ('AAA','NEW_DIR','INNER')]
                    assert [v[0] for v in entries]==names
                    assert [v[2] for v in entries]==[1,1,1,3]
                    assert entries[0][1]==root_lba
                    mappings.append(entries)
                    for i,expected in ((1,root_lba),(2,root_lba),(3,entries[2][1])):
                        lba=entries[i][1]
                        child=multi_dir[lba*B:(lba+1)*B]
                        assert struct.unpack_from('<I',child,child[0]+2)[0]==expected
                        if not view:
                            assert px_count(child[:child[0]])==(3 if i==2 else 2)
                            assert px_count(child[child[0]:child[0]+child[child[0]]])==(3 if i==3 else 4)
                assert mappings[0]==mappings[1]
            assert struct.unpack_from('<I',multi_dir,lvid+80)[0]==(
                multi_free-(4 if root_kind=='rr-only' else 8)-2)
            assert multi_dir[560*B:562*B]==created_dir[560*B:562*B]
            assert multi_dir[563*B:564*B]==created_dir[563*B:564*B]
            assert multi_dir[575*B:]==created_dir[575*B:]
            multi_out=root/f'rr-shared-multi-parent-mkdir-{root_kind}-{table_allocator}'
            run(inspector,bridge_image,'--extract',multi_out)
            assert (multi_out/'AAA').is_dir()
            assert (multi_out/'NEW_DIR'/'INNER').is_dir()
            assert (multi_out/'rr-spare').read_bytes()==b'I'*B

            # A whole new shared subtree and regular files in one F5/F7
            # transaction. Child entries intentionally precede parents.
            bridge_image.write_bytes(mkdir_root)
            subtree_args=['add','TREE/DEEP/LEAF/ZZ.BIN',second,
                          'mkdir','TREE/DEEP/LEAF','add','TREE/AA.BIN',first,
                          'mkdir','TREE','mkdir','TREE/DEEP']
            result=run(editor,bridge_image,'batchcancelstagedfixed',
                       *subtree_args,success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==mkdir_root
            run(editor,bridge_image,'batch',*subtree_args)
            subtree=bridge_image.read_bytes()
            assert len(subtree)==len(mkdir_root)
            assert read_image(bridge_image)=={
                'TREE/':None,'TREE/AA.BIN':first.read_bytes(),
                'TREE/DEEP/':None,'TREE/DEEP/LEAF/':None,
                'TREE/DEEP/LEAF/ZZ.BIN':second.read_bytes(),
                'SPARE.BIN':b'I'*B}
            assert subtree[28*B:32*B]==mkdir_root[28*B:32*B]
            assert subtree[560*B:562*B]==mkdir_root[560*B:562*B]
            assert subtree[563*B:564*B]==mkdir_root[563*B:564*B]
            assert subtree[575*B:]==mkdir_root[575*B:]
            for view,vd_lba,root_lba in ((0,16,20),(1,18,341)):
                if view and root_kind=='rr-only':continue
                size=struct.unpack_from('<I',subtree,vd_lba*B+132)[0]
                assert struct.unpack_from('>I',subtree,vd_lba*B+136)[0]==size
                mappings=[]
                for big,field in ((False,140),(True,148)):
                    fmt='>' if big else '<'
                    table_lba=struct.unpack_from(fmt+'I',subtree,vd_lba*B+field)[0]
                    table=subtree[table_lba*B:table_lba*B+size]
                    p=0
                    entries=[]
                    while p<len(table):
                        n=table[p]
                        assert n and p+8+n+(n%2)<=len(table)
                        name=table[p+8:p+8+n]
                        lba,number=struct.unpack_from(fmt+'IH',table,p+2)
                        entries.append((name,lba,number))
                        p+=8+n+(n%2)
                    names=[b'\x00']+[v.encode('utf-16-be' if view else 'ascii')
                                      for v in ('TREE','DEEP','LEAF')]
                    assert [v[0] for v in entries]==names
                    assert [v[2] for v in entries]==[1,1,2,3]
                    assert entries[0][1]==root_lba
                    mappings.append(entries)
                    for i in range(1,4):
                        lba=entries[i][1]
                        child=subtree[lba*B:(lba+1)*B]
                        assert struct.unpack_from('<I',child,2)[0]==lba
                        assert struct.unpack_from('<I',child,child[0]+2)[0]==entries[i-1][1]
                        if not view:
                            assert px_count(child[:child[0]])==(2 if i==3 else 3)
                            assert px_count(child[child[0]:child[0]+child[child[0]]])==3
                assert mappings[0]==mappings[1]
            assert struct.unpack_from('<I',subtree,lvid+80)[0]==(
                len(mkdir_free)-(5 if root_kind=='rr-only' else 10)-8)
            subtree_out=root/f'rr-shared-subtree-{root_kind}-{table_allocator}'
            run(inspector,bridge_image,'--extract',subtree_out)
            assert (subtree_out/'TREE'/'AA.BIN').read_bytes()==first.read_bytes()
            assert (subtree_out/'TREE'/'DEEP'/'LEAF'/'ZZ.BIN').read_bytes()==second.read_bytes()
            assert (subtree_out/'rr-spare').read_bytes()==b'I'*B

            # F5 into an established non-root leaf can require fresh
            # optical directory extents and new path tables. The old
            # directory and table sectors must remain byte-identical.
            bridge_image.write_bytes(created_dir)
            grow_names=[f'G_{i:02d}_'+('B'*55)+'.BIN' for i in range(14)]
            grow_args=[]
            for name in reversed(grow_names):
                grow_args+=['add','NEW_DIR/'+name,first]
            result=run(editor,bridge_image,'batchcancelstagedfixed',
                       *grow_args,success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==created_dir
            run(editor,bridge_image,'batch',*grow_args)
            grown=bridge_image.read_bytes()
            assert len(grown)==len(created_dir)
            grown_expected={'NEW_DIR/':None,'SPARE.BIN':b'I'*B}
            grown_expected.update({'NEW_DIR/'+n:first.read_bytes() for n in grow_names})
            assert read_image(bridge_image)==grown_expected
            grown_metadata=0
            for view,vd_lba,root_lba in ((0,16,20),(1,18,341)):
                if view and root_kind=='rr-only':continue
                ident='NEW_DIR'.encode('utf-16-be' if view else 'ascii')
                def growth_incoming(raw):
                    p=root_lba*B
                    while raw[p]:
                        rec=raw[p:p+raw[p]]
                        if rec[33:33+rec[32]]==ident:return rec
                        p+=len(rec)
                    raise AssertionError('missing NEW_DIR')
                old_rec=growth_incoming(created_dir)
                new_rec=growth_incoming(grown)
                old_lba,old_size=struct.unpack_from('<I',old_rec,2)[0],struct.unpack_from('<I',old_rec,10)[0]
                new_lba,new_size=struct.unpack_from('<I',new_rec,2)[0],struct.unpack_from('<I',new_rec,10)[0]
                assert old_size==B and new_size>=2*B and new_size%B==0
                assert new_lba!=old_lba
                assert struct.unpack_from('>I',new_rec,6)[0]==new_lba
                assert struct.unpack_from('>I',new_rec,14)[0]==new_size
                assert grown[old_lba*B:old_lba*B+old_size]==created_dir[old_lba*B:old_lba*B+old_size]
                patched=bytearray(old_rec)
                both(patched,2,new_lba)
                both(patched,10,new_size)
                assert new_rec==patched
                records=[]
                for at in range(new_lba*B,new_lba*B+new_size,B):
                    sector=grown[at:at+B]
                    pos=0
                    while pos<B and sector[pos]:
                        n=sector[pos]
                        assert n>=34 and pos+n<=B
                        records.append(sector[pos:pos+n])
                        pos+=n
                    assert sector[pos:]==bytes(B-pos)
                assert len(records)==len(grow_names)+2
                assert struct.unpack_from('<I',records[0],2)[0]==new_lba
                assert struct.unpack_from('>I',records[0],6)[0]==new_lba
                assert struct.unpack_from('<I',records[0],10)[0]==new_size
                assert struct.unpack_from('>I',records[0],14)[0]==new_size
                assert struct.unpack_from('<I',records[1],2)[0]==root_lba
                assert [r[33:33+r[32]] for r in records[2:]]==[
                    (n+';1').encode('utf-16-be' if view else 'ascii') for n in grow_names]
                grown_metadata+=new_size//B
                table_size=struct.unpack_from('<I',grown,vd_lba*B+132)[0]
                assert table_size==struct.unpack_from('<I',created_dir,vd_lba*B+132)[0]
                for big,field in ((False,140),(True,148)):
                    fmt='>' if big else '<'
                    old_table=struct.unpack_from(fmt+'I',created_dir,vd_lba*B+field)[0]
                    new_table=struct.unpack_from(fmt+'I',grown,vd_lba*B+field)[0]
                    table_blocks=(table_size+B-1)//B
                    grown_metadata+=table_blocks
                    assert new_table!=old_table
                    assert grown[old_table*B:(old_table+table_blocks)*B]==created_dir[old_table*B:(old_table+table_blocks)*B]
                    data=grown[new_table*B:new_table*B+table_size]
                    assert struct.unpack_from(fmt+'IH',data,2)==(root_lba,1)
                    assert struct.unpack_from(fmt+'IH',data,12)==(new_lba,1)
                    assert data[18:18+len(ident)]==ident
            assert struct.unpack_from('<I',grown,lvid+80)[0]==(
                struct.unpack_from('<I',created_dir,lvid+80)[0]-grown_metadata-2*len(grow_names))
            assert grown[560*B:562*B]==created_dir[560*B:562*B]
            assert grown[563*B:564*B]==created_dir[563*B:564*B]
            assert grown[575*B:]==created_dir[575*B:]
            grow_out=root/f'rr-shared-grown-{root_kind}-{table_allocator}'
            run(inspector,bridge_image,'--extract',grow_out)
            for name in grow_names:
                assert (grow_out/'NEW_DIR'/name).read_bytes()==first.read_bytes()

            # Rebuild a root or an established non-leaf directory.
            # Verify descriptor fields, both path tables, the old extent,
            # and every immediate child's dot-dot mapping independently.
            for growth_parent in ('','NEW_DIR'):
                growth_base=bytearray(mkdir_root)
                set_free(growth_base,[(18,14),(48,100)])
                bridge_image.write_bytes(growth_base)
                run(editor,bridge_image,'batch','mkdir','NEW_DIR',
                    'mkdir','NEW_DIR/INNER')
                growth_before=bridge_image.read_bytes()
                growth_expected={'NEW_DIR/':None,'NEW_DIR/INNER/':None,
                                 'SPARE.BIN':b'I'*B}
                args=[]
                for name in reversed(grow_names):
                    target=growth_parent+'/'+name if growth_parent else name
                    args+=['add',target,first]
                    growth_expected[target]=first.read_bytes()
                result=run(editor,bridge_image,'batchcancelstagedfixed',
                           *args,success=False)
                assert result.returncode==3,(result.stdout,result.stderr)
                assert bridge_image.read_bytes()==growth_before
                run(editor,bridge_image,'batch',*args)
                growth_after=bridge_image.read_bytes()
                assert len(growth_after)==len(growth_before)
                assert read_image(bridge_image)==growth_expected
                growth_metadata=0
                for view,vd_lba,root_lba in ((0,16,20),(1,18,341)):
                    if view and root_kind=='rr-only':continue
                    fmt_name='utf-16-be' if view else 'ascii'
                    def growth_tables(raw,big):
                        fmt='>' if big else '<'
                        size=struct.unpack_from('<I',raw,vd_lba*B+132)[0]
                        assert struct.unpack_from('>I',raw,vd_lba*B+136)[0]==size
                        start=struct.unpack_from(fmt+'I',raw,vd_lba*B+(148 if big else 140))[0]
                        table=raw[start*B:start*B+size]
                        entries=[]
                        p=0
                        while p<len(table):
                            n=table[p]
                            assert n and p+8+n+(n%2)<=len(table)
                            lba,parent=struct.unpack_from(fmt+'IH',table,p+2)
                            entries.append((table[p+8:p+8+n],lba,parent))
                            p+=8+n+(n%2)
                        return start,size,entries
                    old_table,old_bytes,old_entries=growth_tables(growth_before,False)
                    new_table,new_bytes,new_entries=growth_tables(growth_after,False)
                    assert old_bytes==new_bytes
                    assert [x[0] for x in old_entries]==[
                        b'\x00','NEW_DIR'.encode(fmt_name),'INNER'.encode(fmt_name)]
                    assert [x[2] for x in old_entries]==[1,1,2]
                    assert [x[2] for x in new_entries]==[1,1,2]
                    moved_index=int(bool(growth_parent))
                    old_lba=old_entries[moved_index][1]
                    new_lba=new_entries[moved_index][1]
                    assert old_lba!=new_lba
                    assert all(a==b for i,(a,b) in enumerate(zip(old_entries,new_entries))
                               if i!=moved_index)
                    assert old_entries[moved_index][0]==new_entries[moved_index][0]
                    for big in (False,True):
                        old_table,old_bytes,entries=growth_tables(growth_before,big)
                        new_table,new_bytes,actual=growth_tables(growth_after,big)
                        assert entries==old_entries and actual==new_entries
                        assert old_table!=new_table and old_bytes==new_bytes
                        table_blocks=(old_bytes+B-1)//B
                        growth_metadata+=table_blocks
                        assert growth_after[old_table*B:(old_table+table_blocks)*B]==growth_before[old_table*B:(old_table+table_blocks)*B]
                    old_dot=growth_before[old_lba*B:old_lba*B+growth_before[old_lba*B]]
                    new_dot=growth_after[new_lba*B:new_lba*B+growth_after[new_lba*B]]
                    old_size=struct.unpack_from('<I',old_dot,10)[0]
                    new_size=struct.unpack_from('<I',new_dot,10)[0]
                    assert old_size==B and new_size>=2*B and new_size%B==0
                    growth_metadata+=new_size//B
                    def mapped_record(record):
                        data=bytearray(record)
                        both(data,2,new_lba)
                        both(data,10,new_size)
                        return data
                    assert new_dot==mapped_record(old_dot)
                    assert growth_after[old_lba*B:(old_lba+1)*B]==growth_before[old_lba*B:(old_lba+1)*B]
                    child_lba=old_entries[moved_index+1][1]
                    old_child=growth_before[child_lba*B:(child_lba+1)*B]
                    new_child=growth_after[child_lba*B:(child_lba+1)*B]
                    child_dotdot=old_child[0]
                    child_len=old_child[child_dotdot]
                    expect_child=bytearray(old_child)
                    expect_child[child_dotdot:child_dotdot+child_len]=mapped_record(
                        old_child[child_dotdot:child_dotdot+child_len])
                    assert new_child==expect_child
                    old_vd=growth_before[vd_lba*B:(vd_lba+1)*B]
                    new_vd=growth_after[vd_lba*B:(vd_lba+1)*B]
                    expected_vd=bytearray(old_vd)
                    expected_vd[132:156]=new_vd[132:156]
                    if not growth_parent:
                        expected_vd[156:190]=mapped_record(old_vd[156:190])
                        old_up=old_lba*B+old_dot[0]
                        new_up=new_lba*B+new_dot[0]
                        assert growth_after[new_up:new_up+growth_after[new_up]]==mapped_record(
                            growth_before[old_up:old_up+growth_before[old_up]])
                    else:
                        p=root_lba*B
                        while growth_before[p]:
                            rec=growth_before[p:p+growth_before[p]]
                            if rec[33:33+rec[32]]=='NEW_DIR'.encode(fmt_name):break
                            p+=len(rec)
                        assert growth_before[p]
                        assert growth_after[p:p+len(rec)]==mapped_record(rec)
                    assert new_vd==expected_vd
                assert struct.unpack_from('<I',growth_after,lvid+80)[0]==(
                    struct.unpack_from('<I',growth_before,lvid+80)[0]-
                    growth_metadata-2*len(grow_names))
                assert growth_after[560*B:562*B]==growth_before[560*B:562*B]
                assert growth_after[563*B:564*B]==growth_before[563*B:564*B]
                assert growth_after[575*B:]==growth_before[575*B:]
                out=root/f'rr-growth-{growth_parent or "root"}-{root_kind}-{table_allocator}'
                run(inspector,bridge_image,'--extract',out)
                assert (out/'NEW_DIR'/'INNER').is_dir()
                for name in grow_names:
                    assert (out/growth_parent/name).read_bytes()==first.read_bytes()

            # Simultaneously grow the root and its existing child. In a
            # mixed F5/F7 batch, their PX counts and incoming extents
            # change together, and new child backlinks use the new LBA.
            for mixed_growth in (False,True):
                multi_base=bytearray(mkdir_root)
                set_free(multi_base,[(18,14),(48,150)])
                bridge_image.write_bytes(multi_base)
                run(editor,bridge_image,'batch','mkdir','NEW_DIR',
                    'mkdir','NEW_DIR/INNER')
                multi_before=bridge_image.read_bytes()
                multi_expected={'NEW_DIR/':None,'NEW_DIR/INNER/':None,
                                'SPARE.BIN':b'I'*B}
                multi_growth_args=[]
                for name in reversed(grow_names):
                    multi_growth_args+=['add',name,first,
                                        'add','NEW_DIR/'+name,first]
                    multi_expected[name]=first.read_bytes()
                    multi_expected['NEW_DIR/'+name]=first.read_bytes()
                if mixed_growth:
                    multi_growth_args+=['add','NEW_DIR/EXTRA/FILE.BIN',first,
                                        'mkdir','NEW_DIR/EXTRA','mkdir','ROOT_EXTRA']
                    multi_expected.update({'NEW_DIR/EXTRA/':None,'ROOT_EXTRA/':None,
                                           'NEW_DIR/EXTRA/FILE.BIN':first.read_bytes()})
                result=run(editor,bridge_image,'batchcancelstagedfixed',
                           *multi_growth_args,success=False)
                assert result.returncode==3,(result.stdout,result.stderr)
                assert bridge_image.read_bytes()==multi_before
                run(editor,bridge_image,'batch',*multi_growth_args)
                multi_after=bridge_image.read_bytes()
                assert len(multi_after)==len(multi_before)
                assert read_image(bridge_image)==multi_expected
                for view,vd_lba in ((0,16),(1,18)):
                    if view and root_kind=='rr-only':continue
                    fmt_name='utf-16-be' if view else 'ascii'
                    def path_entries(raw,big):
                        fmt='>' if big else '<'
                        size=struct.unpack_from('<I',raw,vd_lba*B+132)[0]
                        assert struct.unpack_from('>I',raw,vd_lba*B+136)[0]==size
                        start=struct.unpack_from(fmt+'I',raw,vd_lba*B+(148 if big else 140))[0]
                        data=raw[start*B:start*B+size]
                        entries=[]
                        p=0
                        while p<len(data):
                            n=data[p]
                            assert n and p+8+n+(n%2)<=len(data)
                            loc,parent=struct.unpack_from(fmt+'IH',data,p+2)
                            name=data[p+8:p+8+n]
                            if not entries:
                                assert name==b'\x00' and parent==1
                                key=''
                            else:
                                assert 1<=parent<=len(entries)
                                base=entries[parent-1][0]
                                leaf=name.decode(fmt_name)
                                key=base+'/'+leaf if base else leaf
                            entries.append((key,loc,parent))
                            p+=8+n+(n%2)
                        return start,size,entries
                    old_start,old_bytes,old_entries=path_entries(multi_before,False)
                    new_start,new_bytes,new_entries=path_entries(multi_after,False)
                    old_dirs={key:loc for key,loc,_ in old_entries}
                    new_dirs={key:loc for key,loc,_ in new_entries}
                    assert set(new_dirs)==({'','NEW_DIR','NEW_DIR/INNER',
                                           'NEW_DIR/EXTRA','ROOT_EXTRA'} if mixed_growth
                                          else set(old_dirs))
                    for big in (False,True):
                        old_start,old_bytes,entries=path_entries(multi_before,big)
                        new_start,new_bytes,actual=path_entries(multi_after,big)
                        assert entries==old_entries and actual==new_entries
                        assert old_start!=new_start
                        count=(old_bytes+B-1)//B
                        assert multi_after[old_start*B:(old_start+count)*B]==multi_before[old_start*B:(old_start+count)*B]
                    def directory_records(raw,lba):
                        size=struct.unpack_from('<I',raw,lba*B+10)[0]
                        assert size and size%B==0
                        result=[]
                        for at in range(lba*B,lba*B+size,B):
                            p=0
                            sector=raw[at:at+B]
                            while p<B and sector[p]:
                                n=sector[p]
                                assert n>=34 and p+n<=B
                                result.append(sector[p:p+n])
                                p+=n
                            assert sector[p:]==bytes(B-p)
                        return result
                    def verify_mapping(rec,lba,size):
                        assert struct.unpack_from('<I',rec,2)[0]==lba
                        assert struct.unpack_from('>I',rec,6)[0]==lba
                        assert struct.unpack_from('<I',rec,10)[0]==size
                        assert struct.unpack_from('>I',rec,14)[0]==size
                    for key in ('','NEW_DIR'):
                        old_lba,new_lba=old_dirs[key],new_dirs[key]
                        assert new_lba!=old_lba
                        assert multi_after[old_lba*B:(old_lba+1)*B]==multi_before[old_lba*B:(old_lba+1)*B]
                        recs=directory_records(multi_after,new_lba)
                        size=struct.unpack_from('<I',recs[0],10)[0]
                        assert size>=2*B
                        verify_mapping(recs[0],new_lba,size)
                        parent='' # root is the parent of both these directories
                        parent_lba=new_dirs[parent]
                        parent_size=struct.unpack_from('<I',multi_after,parent_lba*B+10)[0]
                        verify_mapping(recs[1],parent_lba,parent_size)
                        if key:
                            incoming=[r for r in directory_records(multi_after,parent_lba)[2:]
                                      if r[33:33+r[32]]==key.encode(fmt_name)]
                            assert len(incoming)==1
                            verify_mapping(incoming[0],new_lba,size)
                            if not view:
                                assert px_count(recs[0])==(4 if mixed_growth else 3)
                                assert px_count(incoming[0])==(4 if mixed_growth else 3)
                        else:
                            verify_mapping(multi_after[vd_lba*B+156:vd_lba*B+190],
                                           new_lba,size)
                    assert new_dirs['NEW_DIR/INNER']==old_dirs['NEW_DIR/INNER']
                    for key in ('NEW_DIR/INNER','NEW_DIR/EXTRA','ROOT_EXTRA'):
                        if key not in new_dirs:continue
                        parent=key.rpartition('/')[0]
                        parent_lba=new_dirs[parent]
                        parent_size=struct.unpack_from('<I',multi_after,parent_lba*B+10)[0]
                        recs=directory_records(multi_after,new_dirs[key])
                        verify_mapping(recs[1],parent_lba,parent_size)
                        if not view and parent=='NEW_DIR':
                            assert px_count(recs[1])==(4 if mixed_growth else 3)
                assert multi_after[560*B:562*B]==multi_before[560*B:562*B]
                assert multi_after[563*B:564*B]==multi_before[563*B:564*B]
                assert multi_after[575*B:]==multi_before[575*B:]
                out=root/f'rr-multi-growth-{mixed_growth}-{root_kind}-{table_allocator}'
                run(inspector,bridge_image,'--extract',out)
                for name in grow_names:
                    assert (out/name).read_bytes()==first.read_bytes()
                    assert (out/'NEW_DIR'/name).read_bytes()==first.read_bytes()
                if mixed_growth:
                    assert (out/'NEW_DIR'/'EXTRA'/'FILE.BIN').read_bytes()==first.read_bytes()
                    assert (out/'ROOT_EXTRA').is_dir()

            # Recursive shared RRIP deletion: remove a nonempty nested
            # subtree, then its surviving parent, preserving every old
            # unlinked optical directory, payload and path table sector.
            delete_base=bytearray(mkdir_root)
            set_free(delete_base,[(18,14),(48,150)])
            bridge_image.write_bytes(delete_base)
            run(editor,bridge_image,'batch',
                'mkdir','TREE','mkdir','TREE/INNER','mkdir','TREE/INNER/DEEP',
                'mkdir','TREE/KEEP_SUB','mkdir','KEEP',
                'add','TREE/INNER/FILE.BIN',first,
                'add','TREE/INNER/DEEP/OTHER.BIN',second,
                'add','TREE/FILE.BIN',first,'add','KEEP/NEW.BIN',second)
            recursive_expected={'TREE/':None,'TREE/INNER/':None,
                'TREE/INNER/DEEP/':None,'TREE/KEEP_SUB/':None,'KEEP/':None,
                'TREE/INNER/FILE.BIN':first.read_bytes(),
                'TREE/INNER/DEEP/OTHER.BIN':second.read_bytes(),
                'TREE/FILE.BIN':first.read_bytes(),
                'KEEP/NEW.BIN':second.read_bytes(),'SPARE.BIN':b'I'*B}
            assert read_image(bridge_image)==recursive_expected
            # Mix regular-file deletion with additions to existing
            # directories, optionally adding an F7 subtree. Exercise
            # the RRIP/ISO/Joliet aliases of the original shared file.
            mixed_rr_before=bridge_image.read_bytes()
            for make_dir in (False,True):
                bridge_image.write_bytes(mixed_rr_before)
                mixed_rr_args=['delete','rr-spare',
                    'delete','TREE/INNER/FILE.BIN',
                    'add','TREE/INNER/ADDED.BIN',second,
                    'add','NEW_ROOT.BIN',first]
                mixed_rr_expected=dict(recursive_expected)
                del mixed_rr_expected['SPARE.BIN']
                del mixed_rr_expected['TREE/INNER/FILE.BIN']
                mixed_rr_expected.update({'TREE/INNER/ADDED.BIN':second.read_bytes(),
                                          'NEW_ROOT.BIN':first.read_bytes()})
                if make_dir:
                    mixed_rr_args+=['mkdir','EXTRA','add','EXTRA/NEW.BIN',first]
                    mixed_rr_expected.update({'EXTRA/':None,'EXTRA/NEW.BIN':first.read_bytes()})
                result=run(editor,bridge_image,'batchcancelstagedfixed',
                           *mixed_rr_args,success=False)
                assert result.returncode==3,(result.stdout,result.stderr)
                assert bridge_image.read_bytes()==mixed_rr_before
                run(editor,bridge_image,'batch',*mixed_rr_args)
                mixed_rr_after=bridge_image.read_bytes()
                assert len(mixed_rr_after)==len(mixed_rr_before)
                assert read_image(bridge_image)==mixed_rr_expected
                for view,vd_lba in ((0,16),(1,18)):
                    if view and root_kind=='rr-only':continue
                    fmt_name='utf-16-be' if view else 'ascii'
                    def child_record(raw,parent,name):
                        ident=name.encode(fmt_name)
                        found=[r for r in directory_records(raw,parent)[2:]
                               if r[33:33+r[32]]==ident]
                        assert len(found)==1
                        return found[0]
                    old_root=struct.unpack_from('<I',mixed_rr_before,vd_lba*B+158)[0]
                    new_root=struct.unpack_from('<I',mixed_rr_after,vd_lba*B+158)[0]
                    assert old_root==new_root
                    old_tree=struct.unpack_from('<I',child_record(
                        mixed_rr_before,old_root,'TREE'),2)[0]
                    old_inner=struct.unpack_from('<I',child_record(
                        mixed_rr_before,old_tree,'INNER'),2)[0]
                    old_file=child_record(mixed_rr_before,old_inner,'FILE.BIN;1')
                    old_lba=struct.unpack_from('<I',old_file,2)[0]
                    old_length=struct.unpack_from('<I',old_file,10)[0]
                    old_span=(old_length+B-1)//B*B
                    assert mixed_rr_after[old_lba*B:old_lba*B+old_span]==mixed_rr_before[old_lba*B:old_lba*B+old_span]
                    new_tree=struct.unpack_from('<I',child_record(
                        mixed_rr_after,new_root,'TREE'),2)[0]
                    new_inner=struct.unpack_from('<I',child_record(
                        mixed_rr_after,new_tree,'INNER'),2)[0]
                    root_names={r[33:33+r[32]] for r in directory_records(mixed_rr_after,new_root)[2:]}
                    old_alias='joliet-spare;1' if view else 'SPARE.BIN;1'
                    assert old_alias.encode(fmt_name) not in root_names
                    inner_names={r[33:33+r[32]] for r in directory_records(mixed_rr_after,new_inner)[2:]}
                    assert 'FILE.BIN;1'.encode(fmt_name) not in inner_names
                    added_rec=child_record(mixed_rr_after,new_inner,'ADDED.BIN;1')
                    added_lba=struct.unpack_from('<I',added_rec,2)[0]
                    assert added_lba!=old_lba
                    assert mixed_rr_after[added_lba*B:added_lba*B+len(second.read_bytes())]==second.read_bytes()
                assert mixed_rr_after[560*B:561*B]==mixed_rr_before[560*B:561*B]
                assert mixed_rr_after[563*B:564*B]==mixed_rr_before[563*B:564*B]
                assert mixed_rr_after[575*B:]==mixed_rr_before[575*B:]
                out=root/f'rr-mixed-delete-add-{make_dir}-{root_kind}-{table_allocator}'
                run(inspector,bridge_image,'--extract',out)
                assert not (out/'rr-spare').exists()
                assert not (out/'TREE'/'INNER'/'FILE.BIN').exists()
                assert (out/'TREE'/'INNER'/'ADDED.BIN').read_bytes()==second.read_bytes()
                assert (out/'NEW_ROOT.BIN').read_bytes()==first.read_bytes()
                if make_dir:assert (out/'EXTRA'/'NEW.BIN').read_bytes()==first.read_bytes()
            # Replace existing shared files (both growing and shrinking)
            # while deleting a sibling, adding a file and creating F7.
            # All original record bytes except the two both-endian
            # mapping fields must survive, including the CE-based alias.
            bridge_image.write_bytes(mixed_rr_before)
            rr_replace_args=['add','rr-spare',second,
                'add','TREE/INNER/DEEP/OTHER.BIN',first,
                'delete','TREE/INNER/FILE.BIN',
                'add','TREE/INNER/ADDED.BIN',second,
                'mkdir','EXTRA','add','EXTRA/NEW.BIN',first]
            rr_replace_expected=dict(recursive_expected)
            rr_replace_expected['SPARE.BIN']=second.read_bytes()
            rr_replace_expected['TREE/INNER/DEEP/OTHER.BIN']=first.read_bytes()
            del rr_replace_expected['TREE/INNER/FILE.BIN']
            rr_replace_expected.update({'TREE/INNER/ADDED.BIN':second.read_bytes(),
                                         'EXTRA/':None,'EXTRA/NEW.BIN':first.read_bytes()})
            result=run(editor,bridge_image,'batchcancelstagedfixed',
                       *rr_replace_args,success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==mixed_rr_before
            run(editor,bridge_image,'batch',*rr_replace_args)
            rr_replace_after=bridge_image.read_bytes()
            assert len(rr_replace_after)==len(mixed_rr_before)
            assert read_image(bridge_image)==rr_replace_expected
            for view,vd_lba in ((0,16),(1,18)):
                if view and root_kind=='rr-only':continue
                fmt_name='utf-16-be' if view else 'ascii'
                def rr_replace_find(raw,parts):
                    loc=struct.unpack_from('<I',raw,vd_lba*B+158)[0]
                    for part in parts[:-1]:
                        loc=struct.unpack_from('<I',child_record(raw,loc,part),2)[0]
                    return child_record(raw,loc,parts[-1])
                for parts,source in ((('joliet-spare;1' if view else 'SPARE.BIN;1',),second),
                    (('TREE','INNER','DEEP','OTHER.BIN;1'),first)):
                    rr_old_rec=rr_replace_find(mixed_rr_before,parts)
                    rr_new_rec=rr_replace_find(rr_replace_after,parts)
                    rr_old_lba=struct.unpack_from('<I',rr_old_rec,2)[0]
                    rr_old_len=struct.unpack_from('<I',rr_old_rec,10)[0]
                    rr_new_lba=struct.unpack_from('<I',rr_new_rec,2)[0]
                    rr_new_len=struct.unpack_from('<I',rr_new_rec,10)[0]
                    assert rr_new_lba!=rr_old_lba and rr_new_len==len(source.read_bytes())
                    rr_rec_expected=bytearray(rr_old_rec)
                    both(rr_rec_expected,2,rr_new_lba)
                    both(rr_rec_expected,10,rr_new_len)
                    assert rr_new_rec==rr_rec_expected
                    rr_old_span=(rr_old_len+B-1)//B*B
                    assert rr_replace_after[rr_old_lba*B:rr_old_lba*B+rr_old_span]==mixed_rr_before[rr_old_lba*B:rr_old_lba*B+rr_old_span]
                    assert rr_replace_after[rr_new_lba*B:rr_new_lba*B+rr_new_len]==source.read_bytes()
            assert rr_replace_after[563*B:564*B]==mixed_rr_before[563*B:564*B]
            assert rr_replace_after[575*B:]==mixed_rr_before[575*B:]
            rr_replace_out=root/f'rr-mixed-replace-{root_kind}-{table_allocator}'
            run(inspector,bridge_image,'--extract',rr_replace_out)
            assert (rr_replace_out/'rr-spare').read_bytes()==second.read_bytes()
            assert (rr_replace_out/'TREE'/'INNER'/'DEEP'/'OTHER.BIN').read_bytes()==first.read_bytes()
            assert not (rr_replace_out/'TREE'/'INNER'/'FILE.BIN').exists()
            assert (rr_replace_out/'EXTRA'/'NEW.BIN').read_bytes()==first.read_bytes()
            # Delete entire existing subtrees while allocating new
            # files and directories and replacing a surviving file.
            # Compare both path tables and preserve unlinked optical bytes.
            for selection in ('TREE/INNER','TREE'):
                bridge_image.write_bytes(mixed_rr_before)
                mixed_parent=selection.rpartition('/')[0]
                new_dir=(mixed_parent+'/' if mixed_parent else '')+'REBUILT'
                mixed_tree_args=['delete',selection,
                    'delete',selection+'/FILE.BIN',
                    'add','KEEP/NEW.BIN',first,
                    'add','NEW_ROOT.BIN',second,
                    'mkdir',new_dir,'add',new_dir+'/CHILD.BIN',first]
                mixed_tree_expected={k:v for k,v in recursive_expected.items()
                                     if not k.startswith(selection+'/')}
                mixed_tree_expected.update({'KEEP/NEW.BIN':first.read_bytes(),
                    'NEW_ROOT.BIN':second.read_bytes(),new_dir+'/':None,
                    new_dir+'/CHILD.BIN':first.read_bytes()})
                # Same-parent net link-count change, not merely a rename.
                if mixed_parent:
                    extra=mixed_parent+'/MORE'
                    mixed_tree_args+=['mkdir',extra]
                    mixed_tree_expected[extra+'/']=None
                result=run(editor,bridge_image,'batchcancelstagedfixed',
                           *mixed_tree_args,success=False)
                assert result.returncode==3,(result.stdout,result.stderr)
                assert bridge_image.read_bytes()==mixed_rr_before
                run(editor,bridge_image,'batch',*mixed_tree_args)
                mixed_tree_after=bridge_image.read_bytes()
                assert len(mixed_tree_after)==len(mixed_rr_before)
                assert read_image(bridge_image)==mixed_tree_expected
                for view,vd_lba in ((0,16),(1,18)):
                    if view and root_kind=='rr-only':continue
                    fmt_name='utf-16-be' if view else 'ascii'
                    def mixed_tree_table(raw,big_endian):
                        fmt='>' if big_endian else '<'
                        size=struct.unpack_from('<I',raw,vd_lba*B+132)[0]
                        assert struct.unpack_from('>I',raw,vd_lba*B+136)[0]==size
                        loc=struct.unpack_from(fmt+'I',raw,vd_lba*B+
                                               (148 if big_endian else 140))[0]
                        table=raw[loc*B:loc*B+size]
                        entries=[]
                        p=0
                        while p<len(table):
                            n=table[p]
                            assert n and p+8+n+(n%2)<=len(table)
                            lba,parent=struct.unpack_from(fmt+'IH',table,p+2)
                            ident=table[p+8:p+8+n]
                            if not entries:
                                assert ident==b'\x00' and parent==1
                                key=''
                            else:
                                assert 1<=parent<=len(entries)
                                base=entries[parent-1][0]
                                leaf=ident.decode(fmt_name)
                                key=base+'/'+leaf if base else leaf
                            entries.append((key,lba))
                            p+=8+n+(n%2)
                        return loc,size,dict(entries)
                    old_table,old_size,old_dirs=mixed_tree_table(mixed_rr_before,False)
                    new_table,new_size,new_dirs=mixed_tree_table(mixed_tree_after,False)
                    assert set(new_dirs)=={''}|{k[:-1] for k,v in mixed_tree_expected.items() if v is None}
                    assert selection not in new_dirs
                    for big_endian in (False,True):
                        old_table,old_size,old_view=mixed_tree_table(mixed_rr_before,big_endian)
                        new_table,new_size,new_view=mixed_tree_table(mixed_tree_after,big_endian)
                        assert old_view==old_dirs and new_view==new_dirs
                        assert new_table!=old_table
                        mixed_path_blocks=(old_size+B-1)//B
                        assert mixed_tree_after[old_table*B:(old_table+mixed_path_blocks)*B]==mixed_rr_before[old_table*B:(old_table+mixed_path_blocks)*B]
                    for key,lba in old_dirs.items():
                        if key in new_dirs:continue
                        length=struct.unpack_from('<I',mixed_rr_before,lba*B+10)[0]
                        assert mixed_tree_after[lba*B:lba*B+length]==mixed_rr_before[lba*B:lba*B+length]
                        for rec in directory_records(mixed_rr_before,lba)[2:]:
                            if rec[25]&2:continue
                            start=struct.unpack_from('<I',rec,2)[0]*B
                            size=struct.unpack_from('<I',rec,10)[0]
                            span=(size+B-1)//B*B
                            assert mixed_tree_after[start:start+span]==mixed_rr_before[start:start+span]
                    if not view and mixed_parent:
                        assert px_count(directory_records(mixed_tree_after,new_dirs[mixed_parent])[0])==5
                        for key in (mixed_parent+'/KEEP_SUB',new_dir,extra):
                            assert px_count(directory_records(mixed_tree_after,new_dirs[key])[1])==5
                assert mixed_tree_after[563*B:564*B]==mixed_rr_before[563*B:564*B]
                assert mixed_tree_after[575*B:]==mixed_rr_before[575*B:]
                mixed_tree_out=root/f'rr-mixed-tree-{selection.replace("/","-")}-{root_kind}-{table_allocator}'
                run(inspector,bridge_image,'--extract',mixed_tree_out)
                assert not (mixed_tree_out/selection).exists()
                assert (mixed_tree_out/'KEEP'/'NEW.BIN').read_bytes()==first.read_bytes()
                assert (mixed_tree_out/new_dir/'CHILD.BIN').read_bytes()==first.read_bytes()
            bridge_image.write_bytes(mixed_rr_before)
            for selection in ('TREE/INNER','TREE'):
                delete_before=bridge_image.read_bytes()
                # Creation or replacement inside a selected subtree
                # must still be rejected, even when another edit is valid.
                run(editor,bridge_image,'batch','delete',selection,
                    'add',selection+'/NO.BIN',first,
                    'add','KEEP/NO.BIN',first,success=False)
                assert bridge_image.read_bytes()==delete_before
                # The repeated explicit descendant selection is folded
                # into the exact recursive set, never reclaimed twice.
                args=['delete',selection,
                      'delete',selection+'/FILE.BIN']
                result=run(editor,bridge_image,'batchcancelstagedfixed',
                           *args,success=False)
                assert result.returncode==3,(result.stdout,result.stderr)
                assert bridge_image.read_bytes()==delete_before
                run(editor,bridge_image,'batch',*args)
                delete_after=bridge_image.read_bytes()
                assert len(delete_after)==len(delete_before)
                recursive_expected={k:v for k,v in recursive_expected.items()
                                    if not k.startswith(selection+'/')}
                assert read_image(bridge_image)==recursive_expected
                for view,vd_lba in ((0,16),(1,18)):
                    if view and root_kind=='rr-only':continue
                    fmt_name='utf-16-be' if view else 'ascii'
                    def removal_table(raw,big_endian):
                        fmt='>' if big_endian else '<'
                        size=struct.unpack_from('<I',raw,vd_lba*B+132)[0]
                        assert struct.unpack_from('>I',raw,vd_lba*B+136)[0]==size
                        lba=struct.unpack_from(fmt+'I',raw,vd_lba*B+
                                               (148 if big_endian else 140))[0]
                        table=raw[lba*B:lba*B+size]
                        entries=[]
                        p=0
                        while p<len(table):
                            n=table[p]
                            assert n and p+8+n+(n%2)<=len(table)
                            loc,parent=struct.unpack_from(fmt+'IH',table,p+2)
                            ident=table[p+8:p+8+n]
                            if not entries:
                                assert ident==b'\x00' and parent==1
                                key=''
                            else:
                                assert 1<=parent<=len(entries)
                                base=entries[parent-1][0]
                                leaf=ident.decode(fmt_name)
                                key=base+'/'+leaf if base else leaf
                            entries.append((key,loc))
                            p+=8+n+(n%2)
                        return lba,size,entries
                    old_table,old_size,old_entries=removal_table(delete_before,False)
                    new_table,new_size,new_entries=removal_table(delete_after,False)
                    expected_entries=[(k,lba) for k,lba in old_entries
                        if k!=selection and not k.startswith(selection+'/')]
                    assert new_entries==expected_entries
                    assert new_size<old_size
                    for big_endian in (False,True):
                        old_table,old_size,entries=removal_table(delete_before,big_endian)
                        new_table,new_size,actual=removal_table(delete_after,big_endian)
                        assert entries==old_entries and actual==new_entries
                        assert new_table!=old_table
                        removal_table_blocks=(old_size+B-1)//B
                        assert delete_after[old_table*B:(old_table+removal_table_blocks)*B]==delete_before[old_table*B:(old_table+removal_table_blocks)*B]
                    old_dirs=dict(old_entries)
                    new_dirs=dict(new_entries)
                    for key,lba in old_entries:
                        if key in new_dirs:continue
                        length=struct.unpack_from('<I',delete_before,lba*B+10)[0]
                        # UDF releases its own descriptors and file
                        # blocks, but original optical bytes remain.
                        assert delete_after[lba*B:lba*B+length]==delete_before[lba*B:lba*B+length]
                        for rec in directory_records(delete_before,lba)[2:]:
                            if rec[25]&2:continue
                            start=struct.unpack_from('<I',rec,2)[0]*B
                            size=struct.unpack_from('<I',rec,10)[0]
                            span=(size+B-1)//B*B
                            assert delete_after[start:start+span]==delete_before[start:start+span]
                    parent=selection.rpartition('/')[0]
                    parent_lba=new_dirs[parent]
                    parent_records=directory_records(delete_after,parent_lba)
                    name=selection.rpartition('/')[2].encode(fmt_name)
                    assert all(r[33:33+r[32]]!=name for r in parent_records[2:])
                    if not view and parent=='TREE':
                        assert px_count(parent_records[0])==3
                        incoming=[r for r in directory_records(delete_after,new_dirs[''])[2:]
                                  if r[33:33+r[32]]==b'TREE']
                        assert len(incoming)==1 and px_count(incoming[0])==3
                        kept=directory_records(delete_after,new_dirs['TREE/KEEP_SUB'])
                        assert px_count(kept[1])==3
                assert delete_after[560*B:562*B]==delete_before[560*B:562*B]
                assert delete_after[563*B:564*B]==delete_before[563*B:564*B]
                assert delete_after[575*B:]==delete_before[575*B:]
                out=root/f'rr-delete-tree-{selection.replace("/","-")}-{root_kind}-{table_allocator}'
                run(inspector,bridge_image,'--extract',out)
                assert not (out/selection).exists()
                assert (out/'KEEP'/'NEW.BIN').read_bytes()==second.read_bytes()
                assert (out/'rr-spare').read_bytes()==b'I'*B

            # Newly authored directories can span multiple sectors.
            # Long names exercise both RRIP and literal Joliet packing.
            # Each record must stay within its own logical sector.
            bridge_image.write_bytes(mkdir_root)
            wide_names=[f'F_{i:02d}_'+('A'*55)+'.BIN' for i in range(14)]
            wide_args=['mkdir','WIDE']
            for name in reversed(wide_names):
                wide_args+=['add','WIDE/'+name,first]
            result=run(editor,bridge_image,'batchcancelstagedfixed',
                       *wide_args,success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==mkdir_root
            run(editor,bridge_image,'batch',*wide_args)
            wide=bridge_image.read_bytes()
            assert len(wide)==len(mkdir_root)
            expected={'WIDE/':None,'SPARE.BIN':b'I'*B}
            expected.update({'WIDE/'+name:first.read_bytes() for name in wide_names})
            assert read_image(bridge_image)==expected
            metadata_blocks=0
            for view,vd_lba,root_lba in ((0,16,20),(1,18,341)):
                if view and root_kind=='rr-only':continue
                root_sector=wide[root_lba*B:(root_lba+1)*B]
                pos=0
                directory=None
                while pos<len(root_sector) and root_sector[pos]:
                    n=root_sector[pos]
                    rec=root_sector[pos:pos+n]
                    identifier=rec[33:33+rec[32]]
                    if identifier=='WIDE'.encode('utf-16-be' if view else 'ascii'):
                        directory=rec
                        break
                    pos+=n
                assert directory is not None
                lba=struct.unpack_from('<I',directory,2)[0]
                size=struct.unpack_from('<I',directory,10)[0]
                assert size>=2*B and size%B==0
                assert struct.unpack_from('>I',directory,14)[0]==size
                metadata_blocks+=size//B+2
                records=[]
                for at in range(lba*B,lba*B+size,B):
                    sector=wide[at:at+B]
                    pos=0
                    while pos<B and sector[pos]:
                        n=sector[pos]
                        assert n>=34 and pos+n<=B
                        records.append(sector[pos:pos+n])
                        pos+=n
                    assert sector[pos:]==bytes(B-pos)
                assert len(records)==len(wide_names)+2
                assert struct.unpack_from('<I',records[0],2)[0]==lba
                assert struct.unpack_from('<I',records[0],10)[0]==size
                assert struct.unpack_from('<I',records[1],2)[0]==root_lba
                actual=[r[33:33+r[32]] for r in records[2:]]
                assert actual==[(name+';1').encode('utf-16-be' if view else 'ascii')
                                for name in wide_names]
            # FE for WIDE plus one FE and one payload block per file.
            assert struct.unpack_from('<I',wide,lvid+80)[0]==(
                len(mkdir_free)-metadata_blocks-1-2*len(wide_names))
            assert wide[28*B:32*B]==mkdir_root[28*B:32*B]
            assert wide[560*B:562*B]==mkdir_root[560*B:562*B]
            assert wide[563*B:564*B]==mkdir_root[563*B:564*B]
            assert wide[575*B:]==mkdir_root[575*B:]
            wide_out=root/f'rr-shared-wide-{root_kind}-{table_allocator}'
            run(inspector,bridge_image,'--extract',wide_out)
            for name in wide_names:
                assert (wide_out/'WIDE'/name).read_bytes()==first.read_bytes()

            # Edit an existing multi-sector directory without changing
            # its extent. Two new names sort into different sectors.
            wide_before_free=struct.unpack_from('<I',wide,lvid+80)[0]
            wide_more=['add','WIDE/ZZ.BIN',first,'add','WIDE/AA.BIN',first]
            result=run(editor,bridge_image,'batchcancelstagedfixed',
                       *wide_more,success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==wide
            run(editor,bridge_image,'batch',*wide_more)
            wider=bridge_image.read_bytes()
            assert len(wider)==len(wide)
            expected['WIDE/AA.BIN']=first.read_bytes()
            expected['WIDE/ZZ.BIN']=first.read_bytes()
            assert read_image(bridge_image)==expected
            assert struct.unpack_from('<I',wider,lvid+80)[0]==wide_before_free-4
            extents=[]
            for view,vd_lba,root_lba in ((0,16,20),(1,18,341)):
                if view and root_kind=='rr-only':continue
                root_sector=wide[root_lba*B:(root_lba+1)*B]
                pos=0
                while pos<len(root_sector) and root_sector[pos]:
                    n=root_sector[pos]
                    rec=root_sector[pos:pos+n]
                    if rec[33:33+rec[32]]=='WIDE'.encode('utf-16-be' if view else 'ascii'):
                        break
                    pos+=n
                assert pos<len(root_sector) and root_sector[pos]
                lba,size=struct.unpack_from('<I',rec,2)[0],struct.unpack_from('<I',rec,10)[0]
                assert size>=2*B
                extents.append((lba,size))
                assert wider[root_lba*B:(root_lba+1)*B]==root_sector
                assert wider[vd_lba*B:(vd_lba+1)*B]==wide[vd_lba*B:(vd_lba+1)*B]
                records=[]
                for at in range(lba*B,lba*B+size,B):
                    sector=wider[at:at+B]
                    pos=0
                    while pos<B and sector[pos]:
                        n=sector[pos]
                        assert n>=34 and pos+n<=B
                        records.append(sector[pos:pos+n])
                        pos+=n
                    assert sector[pos:]==bytes(B-pos)
                assert len(records)==len(wide_names)+4
                names=['AA.BIN']+wide_names+['ZZ.BIN']
                assert [r[33:33+r[32]] for r in records[2:]]==[
                    (name+';1').encode('utf-16-be' if view else 'ascii') for name in names]
            assert wider[560*B:562*B]==wide[560*B:562*B]
            assert wider[563*B:564*B]==wide[563*B:564*B]
            assert wider[575*B:]==wide[575*B:]
            wider_out=root/f'rr-shared-wider-{root_kind}-{table_allocator}'
            run(inspector,bridge_image,'--extract',wider_out)
            assert (wider_out/'WIDE'/'AA.BIN').read_bytes()==first.read_bytes()
            assert (wider_out/'WIDE'/'ZZ.BIN').read_bytes()==first.read_bytes()

            # Nonzero tail padding in the second sector must not be
            # accepted as a new record or silently overwritten.
            malformed=bytearray(wider)
            lba,size=extents[0]
            at=lba*B+size-1
            assert malformed[at]==0
            malformed[at]=1
            bridge_image.write_bytes(malformed)
            run(editor,bridge_image,'add','WIDE/TAIL.BIN',first,success=False)
            assert bridge_image.read_bytes()==malformed

            # Long sibling identifiers require multi-sector path tables
            # in both views. The Joliet copies are larger and start at
            # their own independently reserved contiguous LBAs.
            table_root=bytearray(mkdir_root)
            table_free=set_free(table_root,[(18,14),(48,150)])
            bridge_image.write_bytes(table_root)
            table_names=[f'D_{i:02d}_'+('A'*78) for i in range(24)]
            table_args=['mkdir','TABLES','mkdir','SINGLE']
            for name in reversed(table_names):
                table_args+=['mkdir','TABLES/'+name]
            result=run(editor,bridge_image,'batchcancelstagedfixed',
                       *table_args,success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==table_root
            run(editor,bridge_image,'batch',*table_args)
            tables=bridge_image.read_bytes()
            assert len(tables)==len(table_root)
            expected={'TABLES/':None,'SINGLE/':None,'SPARE.BIN':b'I'*B}
            expected.update({'TABLES/'+name+'/':None for name in table_names})
            assert read_image(bridge_image)==expected
            metadata_blocks=0
            optical_sectors=set()
            table_parent_lengths={}
            for view,vd_lba,root_lba in ((0,16,20),(1,18,341)):
                if view and root_kind=='rr-only':continue
                size=struct.unpack_from('<I',tables,vd_lba*B+132)[0]
                assert size>B and struct.unpack_from('>I',tables,vd_lba*B+136)[0]==size
                path_table_blocks=(size+B-1)//B
                assert path_table_blocks==(3 if view else 2)
                starts=[]
                copies=[]
                for big,field in ((False,140),(True,148)):
                    fmt='>' if big else '<'
                    start=struct.unpack_from(fmt+'I',tables,vd_lba*B+field)[0]
                    starts.append(start)
                    span=set(range(start,start+path_table_blocks))
                    assert not optical_sectors&span
                    optical_sectors.update(span)
                    data=tables[start*B:(start+path_table_blocks)*B]
                    assert len(data)==path_table_blocks*B and data[size:]==bytes(path_table_blocks*B-size)
                    entries=[]
                    pos=0
                    crosses=False
                    while pos<size:
                        n=data[pos]
                        assert n and data[pos+1]==0
                        end=pos+8+n+(n%2)
                        assert end<=size
                        crosses|=pos//B!=(end-1)//B
                        name=data[pos+8:pos+8+n]
                        if n%2:assert data[end-1]==0
                        lba,number=struct.unpack_from(fmt+'IH',data,pos+2)
                        entries.append((name,lba,number))
                        pos=end
                    assert pos==size and crosses
                    names=[b'\x00']+[v.encode('utf-16-be' if view else 'ascii')
                                      for v in ['SINGLE','TABLES']+table_names]
                    assert [v[0] for v in entries]==names
                    assert [v[2] for v in entries]==[1,1,1]+[3]*len(table_names)
                    assert entries[0][1]==root_lba
                    copies.append(entries)
                assert starts[1]==starts[0]+path_table_blocks and copies[0]==copies[1]
                metadata_blocks+=2*path_table_blocks
                for index,(_,lba,_) in enumerate(copies[0][1:],1):
                    at=lba*B
                    assert struct.unpack_from('<I',tables,at+2)[0]==lba
                    length=struct.unpack_from('<I',tables,at+10)[0]
                    assert length%B==0 and length>=B
                    assert struct.unpack_from('>I',tables,at+14)[0]==length
                    span=set(range(lba,lba+length//B))
                    assert not optical_sectors&span
                    optical_sectors.update(span)
                    metadata_blocks+=length//B
                    if index==2:
                        table_parent_lengths[view]=length
                    parent=root_lba if index<=2 else copies[0][2][1]
                    assert struct.unpack_from('<I',tables,at+tables[at]+2)[0]==parent
                    if not view:
                        assert px_count(tables[at:at+tables[at]])==(26 if index==2 else 2)
            assert metadata_blocks==len(optical_sectors)
            # The independently packed streams deliberately have unequal
            # directory lengths. Pairing a bridge by size alone would
            # reject its own successfully authored namespace.
            assert table_parent_lengths[0]==4*B
            if root_kind!='rr-only':
                assert table_parent_lengths[1]==3*B
            if root_kind=='plain':
                # An unrelated unequal-length directory may not be
                # matched just because it occupies a unique tree slot.
                # Damage the literal Joliet name without altering its
                # record width or the underlying directory allocation.
                unmatched=bytearray(tables)
                p=341*B
                while p<342*B and unmatched[p]:
                    n=unmatched[p]
                    identifier=bytes(unmatched[p+33:p+33+unmatched[p+32]])
                    if identifier=='TABLES'.encode('utf-16-be'):
                        unmatched[p+34]=ord('X')
                        break
                    p+=n
                assert p<342*B and unmatched[p]
                bridge_image.write_bytes(unmatched)
                run(editor,bridge_image,'mkdir','SINGLE/CHILD',success=False)
                assert bridge_image.read_bytes()==unmatched
                bridge_image.write_bytes(tables)
            used=len(table_free)-struct.unpack_from('<I',tables,lvid+80)[0]
            # One FE per directory, plus the spilled TABLES FID stream.
            assert used==metadata_blocks+2+len(table_names)+2
            assert tables[28*B:32*B]==table_root[28*B:32*B]
            assert tables[560*B:562*B]==table_root[560*B:562*B]
            assert tables[563*B:564*B]==table_root[563*B:564*B]
            assert tables[575*B:]==table_root[575*B:]
            # A second F7 below an independent single-sector sibling
            # verifies all already multi-sector path tables. Corruption
            # after the first sector must cause atomic refusal.
            bad_multi=bytearray(tables)
            start=struct.unpack_from('<I',bad_multi,16*B+140)[0]
            bad_multi[(start+1)*B+1]^=1
            bridge_image.write_bytes(bad_multi)
            run(editor,bridge_image,'mkdir','SINGLE/CHILD',success=False)
            assert bridge_image.read_bytes()==bad_multi
            bridge_image.write_bytes(tables)
            run(editor,bridge_image,'mkdir','SINGLE/CHILD')
            renewed=bridge_image.read_bytes()
            for view,vd_lba in ((0,16),(1,18)):
                if view and root_kind=='rr-only':continue
                length=struct.unpack_from('<I',tables,vd_lba*B+132)[0]
                path_table_blocks=(length+B-1)//B
                for big,field in ((False,140),(True,148)):
                    start=struct.unpack_from(('>' if big else '<')+'I',tables,vd_lba*B+field)[0]
                    assert renewed[start*B:(start+path_table_blocks)*B]==tables[start*B:(start+path_table_blocks)*B]
            expected['SINGLE/CHILD/']=None
            assert read_image(bridge_image)==expected

            # F7 can now update a wide existing parent and its direct
            # children. The new child's dot-dot must use the parent's
            # real multi-sector extent, not a hardcoded sector length.
            bridge_image.write_bytes(tables)
            result=run(editor,bridge_image,'batchcancelstagedfixed',
                       'mkdir','TABLES/EXTRA',success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==tables
            run(editor,bridge_image,'mkdir','TABLES/EXTRA')
            extended=bridge_image.read_bytes()
            expected.pop('SINGLE/CHILD/')
            expected['TABLES/EXTRA/']=None
            assert read_image(bridge_image)==expected
            for view,vd_lba in ((0,16),(1,18)):
                if view and root_kind=='rr-only':continue
                def table_entries(data):
                    length=struct.unpack_from('<I',data,vd_lba*B+132)[0]
                    start=struct.unpack_from('<I',data,vd_lba*B+140)[0]*B
                    payload=data[start:start+length]
                    entries={}
                    p=0
                    while p<length:
                        n=payload[p]
                        assert n and p+8+n+(n%2)<=length
                        name=payload[p+8:p+8+n]
                        entries[name]=struct.unpack_from('<IH',payload,p+2)
                        p+=8+n+(n%2)
                    return entries
                before_entries=table_entries(tables)
                after_entries=table_entries(extended)
                def encoded(name):
                    return name.encode('utf-16-be' if view else 'ascii')
                parent_lba=before_entries[encoded('TABLES')][0]
                assert after_entries[encoded('TABLES')][0]==parent_lba
                at=parent_lba*B
                parent_size=struct.unpack_from('<I',tables,at+10)[0]
                assert parent_size>=2*B
                assert struct.unpack_from('<I',extended,at+10)[0]==parent_size
                for name in table_names+['EXTRA']:
                    child_lba=after_entries[encoded(name)][0]
                    if name!='EXTRA':
                        assert child_lba==before_entries[encoded(name)][0]
                    at=child_lba*B+extended[child_lba*B]
                    assert struct.unpack_from('<I',extended,at+2)[0]==parent_lba
                    assert struct.unpack_from('<I',extended,at+10)[0]==parent_size
                    if not view:
                        assert px_count(extended[at:at+extended[at]])==27
            assert extended[560*B:562*B]==tables[560*B:562*B]
            assert extended[563*B:564*B]==tables[563*B:564*B]
            assert extended[575*B:]==tables[575*B:]

            # The same directory plan cannot publish if the fixed
            # allocator cannot reserve enough metadata and payloads.
            limited=bytearray(mkdir_root)
            set_free(limited,[(18,14)])
            bridge_image.write_bytes(limited)
            run(editor,bridge_image,'batch',*wide_args,success=False)
            assert bridge_image.read_bytes()==limited
            # Without a safe unmapped metadata reservation, even a
            # valid empty directory must leave the entire image intact.
            no_dir_space=bytearray(mkdir_root)
            set_free(no_dir_space,[(18,14)])
            bridge_image.write_bytes(no_dir_space)
            run(editor,bridge_image,'mkdir','NEW_DIR',success=False)
            assert bridge_image.read_bytes()==no_dir_space
            bad_table=bytearray(mkdir_root)
            bad_table[28*B+2]^=1
            bridge_image.write_bytes(bad_table)
            run(editor,bridge_image,'mkdir','NEW_DIR',success=False)
            assert bridge_image.read_bytes()==bad_table

            # Reject folded duplicates and excessive aggregate record
            # capacity before publishing any child. Each small source
            # would fit on its own, but their full record set cannot.
            bridge_image.write_bytes(rr_root)
            run(editor,bridge_image,'batch','add','SAME.BIN',first,
                'add','same.bin',second,success=False)
            assert bridge_image.read_bytes()==rr_root
            too_many=[]
            for i in range(30):
                too_many+=['add',f'LONG_{i:02d}_ROOT_FILE.BIN',first]
            run(editor,bridge_image,'batch',*too_many,success=False)
            assert bridge_image.read_bytes()==rr_root
            # The allocator must refuse an otherwise valid full image.
            exhausted=bytearray(rr_root)
            set_free(exhausted,[(18,1)])
            bridge_image.write_bytes(exhausted)
            run(editor,bridge_image,'add','NEW.BIN',replacement,success=False)
            assert bridge_image.read_bytes()==exhausted

        # RRIP/Joliet resize with both record locations in ordinary
        # sectors, distinct names, and a CE continuation in active spare.
        # A mapped supplementary directory must still fail preflight.
        for rr_resize_kind in ('plain','mbr','gpt'):
            rr_resize=bytearray(rr_joliet)
            both(rr_resize,18*B+158,341)
            jdot=iso_record(341,B,2,b'\x00')
            jparent=iso_record(341,B,2,b'\x01')
            jtarget=iso_record(560,B,0,'joliet-spare;1'.encode('utf-16-be'))
            jdata=jdot+jparent+jtarget+iso_record(
                340,B,0,'joliet-ordinary;1'.encode('utf-16-be'))
            if rr_resize_kind!='plain':
                # Partitioned views can have an unrelated extra entry.
                jdata+=iso_record(565,B,0,'joliet-only;1'.encode('utf-16-be'))
                rr_resize[565*B:566*B]=b'J'*B
            rr_resize[341*B:342*B]=bytes(B)
            rr_resize[341*B:341*B+len(jdata)]=jdata
            globals()['fe'](rr_resize,301,fid(302,'hello')+shared_rr_fid,directory=True)
            rr_resize[561*B:562*B]=shared_bridge[561*B:562*B]
            if rr_resize_kind!='plain':
                rr_resize=partition_envelope(rr_resize,rr_resize_kind,575)
            initial_dual=set_free(rr_resize,[(18,14)])
            bridge_image.write_bytes(rr_resize)
            dual_body=b'RRIP JOLIET SHARED'*400
            replacement.write_bytes(dual_body)
            result=run(editor,bridge_image,'batchcancelstagedfixed',
                       'add','rr-spare',replacement,success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==rr_resize
            run(editor,bridge_image,'add','rr-spare',replacement)
            dual=bridge_image.read_bytes()
            primary_at=20*B+len(dot)+len(iso_record(20,B,2,b'\x01'))
            joliet_at=341*B+len(jdot)+len(jparent)
            new_lba=struct.unpack_from('<I',dual,primary_at+2)[0]
            for record_at in (primary_at,joliet_at):
                assert struct.unpack_from('<I',dual,record_at+2)[0]==new_lba
                assert int.from_bytes(dual[record_at+6:record_at+10],'big')==new_lba
                assert struct.unpack_from('<I',dual,record_at+10)[0]==len(dual_body)
                assert int.from_bytes(dual[record_at+14:record_at+18],'big')==len(dual_body)
            assert len(dual)==len(rr_resize)
            assert dual[new_lba*B:new_lba*B+len(dual_body)]==dual_body
            restored=bytearray(dual[:256*B])
            restored[primary_at+2:primary_at+18]=rr_resize[primary_at+2:primary_at+18]
            assert restored==rr_resize[:256*B]
            restored=bytearray(dual[341*B:342*B])
            relative=joliet_at-341*B+2
            restored[relative:relative+16]=rr_resize[joliet_at+2:joliet_at+18]
            assert restored==rr_resize[341*B:342*B]
            for start,end in ((24,27),(280,282),(316,332),(560,561),(563,564),(575,592)):
                if end<=256:continue
                assert dual[start*B:end*B]==rr_resize[start*B:end*B]
            if rr_resize_kind!='plain':
                assert dual[565*B:566*B]==rr_resize[565*B:566*B]
            allocated=(len(dual_body)+B-1)//B
            assert struct.unpack_from('<I',dual,lvid+80)[0]==len(initial_dual)-allocated+1
            out=root/f'sparable-rrip-dual-resize-{rr_resize_kind}-{table_allocator}'
            run(inspector,bridge_image,'--extract',out)
            assert (out/'rr-spare').read_bytes()==dual_body
            assert read_image(bridge_image)['SPARE.BIN']==dual_body

            # An independent Joliet-only alias of the same extent is
            # ambiguous; it must not be silently retargeted.
            alias=bytearray(rr_resize)
            pos=341*B+len(jdata)
            extra=iso_record(560,B,0,'second-alias;1'.encode('utf-16-be'))
            alias[pos:pos+len(extra)]=extra
            bridge_image.write_bytes(alias)
            run(editor,bridge_image,'add','rr-spare',replacement,success=False)
            assert bridge_image.read_bytes()==alias

            # Both literal directory sectors are independently
            # compacted. The old mapped payload and orphan CE bytes
            # remain untouched; the UDF FE and logical allocation
            # are released in the same transaction.
            bridge_image.write_bytes(rr_resize)
            result=run(editor,bridge_image,'batchcancelstagedfixed',
                       'delete','rr-spare',success=False)
            assert result.returncode==3,(result.stdout,result.stderr)
            assert bridge_image.read_bytes()==rr_resize
            run(editor,bridge_image,'delete','rr-spare')
            removed=bridge_image.read_bytes()
            assert len(removed)==len(rr_resize)
            assert read_image(bridge_image)=={'ORDINARY.BIN':b'O'*B}
            def expected_compaction(raw,at,record_size):
                start=at//B*B
                offset=at-start
                sector=raw[start:start+B]
                return sector[:offset]+sector[offset+record_size:]+bytes(record_size)
            assert removed[20*B:21*B]==expected_compaction(rr_resize,primary_at,len(rr_record))
            assert removed[341*B:342*B]==expected_compaction(rr_resize,joliet_at,len(jtarget))
            assert removed[560*B:561*B]==rr_resize[560*B:561*B]
            assert removed[561*B:562*B]==bytes(B)
            assert removed[563*B:564*B]==rr_resize[563*B:564*B]
            assert removed[:16*B]==rr_resize[:16*B]
            assert removed[24*B:27*B]==rr_resize[24*B:27*B]
            assert removed[575*B:]==rr_resize[575*B:]
            assert struct.unpack_from('<I',removed,lvid+80)[0]==len(initial_dual)+2
            out=root/f'sparable-rrip-dual-deleted-{rr_resize_kind}-{table_allocator}'
            run(inspector,bridge_image,'--extract',out)
            assert not (out/'rr-spare').exists()
            assert (out/'hello').read_bytes()==b'world'

        replacement.write_bytes(payload_bytes)

        # Fully mirrored mixed transaction: replace one shared file,
        # delete another, add a sibling and create a new directory with
        # a file. One reserved optical tree and one UDF transaction.
        mixed_tree=bytearray(tree_image)
        # Retain the original shared payload's block count independently
        # of any later optical path-table sizing or directory fixtures.
        shared_payload_blocks=(len(payload_bytes)+B-1)//B
        assert blocks==shared_payload_blocks
        initial_mixed=set_free(mixed_tree,[(20+shared_payload_blocks,
                                           32-(20+shared_payload_blocks)),(64,5)])
        bridge_image.write_bytes(mixed_tree)
        replace_source=root/f'sparable-mixed-replace-{table_allocator}.bin'
        replace_body=b'REPLACED'*400
        replace_source.write_bytes(replace_body)
        add_source=root/f'sparable-mixed-add-{table_allocator}.bin'
        add_body=b'ADDED SHARED FILE'
        add_source.write_bytes(add_body)
        args=['add','SPARE.BIN',replace_source,'delete','FOLDER/NEW.BIN',
              'add','FOLDER/ADDED.BIN',add_source,'mkdir','SECOND',
              'add','SECOND/CHILD.BIN',add_source]
        result=run(editor,bridge_image,'batchcancelstagedfixed',*args,success=False)
        assert result.returncode==3,(result.stdout,result.stderr)
        assert bridge_image.read_bytes()==mixed_tree
        run(editor,bridge_image,'batch',*args)
        mixed_result=bridge_image.read_bytes()
        expected_mixed={'SPARE.BIN':replace_body,'FOLDER/':None,
            'FOLDER/ADDED.BIN':add_body,'SECOND/':None,'SECOND/CHILD.BIN':add_body}
        assert len(mixed_result)==len(mixed_tree)
        assert read_image(bridge_image)==expected_mixed
        assert struct.unpack_from('<I',mixed_result,561*B+12)[0]==17
        assert mixed_result[563*B:564*B]==bytes(B)
        assert struct.unpack_from('<I',mixed_result,lvid+80)[0]==(
            len(initial_mixed)-5-3-2-2+1+blocks+1)
        for start,end in ((24,27),(280,282),(316,332),(340,344),(560,561),
                          (564,564+blocks),(576,592)):
            assert mixed_result[start*B:end*B]==mixed_tree[start*B:end*B]
        validate_path_tables(bridge_image)
        out=root/f'sparable-mixed-shared-{table_allocator}'
        run(inspector,bridge_image,'--extract',out)
        assert (out/'SPARE.BIN').read_bytes()==replace_body
        assert not (out/'FOLDER'/'NEW.BIN').exists()
        assert (out/'FOLDER'/'ADDED.BIN').read_bytes()==add_body
        assert (out/'SECOND'/'CHILD.BIN').read_bytes()==add_body
        # Fail closed if the original tree is not mirrored or a request
        # attempts to remove and re-create the same path in one batch.
        bridge_image.write_bytes(mixed_tree)
        run(editor,bridge_image,'batch','delete','FOLDER/NEW.BIN',
            'add','FOLDER/NEW.BIN',add_source,success=False)
        assert bridge_image.read_bytes()==mixed_tree
        bridge_image.write_bytes(shared_bridge)
        run(editor,bridge_image,'batch','add','SPARE.BIN',replace_source,
            'add','PRIVATE.BIN',add_source,success=False)
        assert bridge_image.read_bytes()==shared_bridge

        # A shared empty directory has a mapped UDF FE but a separate
        # optical directory. Conflicting add/remove requests are refused;
        # after deleting its file, only the UDF allocation is reclaimed while a new
        # identity-mapped optical tree removes the old directory entry.
        directory_delete=bytearray(tree_image)
        initial_dir_delete=set_free(directory_delete,[
            (20+blocks,32-(20+blocks)),(64,3)])
        bridge_image.write_bytes(directory_delete)
        run(editor,bridge_image,'batch','delete','FOLDER',
            'add','FOLDER/CONFLICT.BIN',replacement,success=False)
        assert bridge_image.read_bytes()==directory_delete
        run(editor,bridge_image,'delete','FOLDER/NEW.BIN')
        empty_dir=bridge_image.read_bytes()
        assert read_image(bridge_image)=={'SPARE.BIN':b'I'*B,'FOLDER/':None}
        assert struct.unpack_from('<I',empty_dir,lvid+80)[0]==len(initial_dir_delete)+1+blocks
        no_tree=bytearray(empty_dir)
        set_free(no_tree,[(19,13)])
        bridge_image.write_bytes(no_tree)
        run(editor,bridge_image,'delete','FOLDER',success=False)
        assert bridge_image.read_bytes()==no_tree
        bridge_image.write_bytes(empty_dir)
        result=run(editor,bridge_image,'batchcancelstagedfixed','delete',
                   'FOLDER',success=False)
        assert result.returncode==3,(result.stdout,result.stderr)
        assert bridge_image.read_bytes()==empty_dir
        run(editor,bridge_image,'delete','FOLDER')
        deleted_dir=bridge_image.read_bytes()
        assert len(deleted_dir)==len(empty_dir)
        assert read_image(bridge_image)=={'SPARE.BIN':b'I'*B}
        assert deleted_dir[562*B:563*B]==bytes(B)
        assert deleted_dir[340*B:344*B]==empty_dir[340*B:344*B]
        assert struct.unpack_from('<I',deleted_dir,lvid+80)[0]==len(initial_dir_delete)+blocks-1
        validate_path_tables(bridge_image)
        for start,end in ((24,27),(280,282),(316,332),(560,562),(563,592)):
            assert deleted_dir[start*B:end*B]==empty_dir[start*B:end*B]
        out=root/f'sparable-shared-empty-dir-{table_allocator}'
        run(inspector,bridge_image,'--extract',out)
        assert not (out/'FOLDER').exists()
        assert (out/'SPARE.BIN').read_bytes()==b'I'*B

        # Recursive shared deletion: three mapped FEs (folder, subfolder,
        # file) are removed in a single transaction. Old optical payload
        # bytes remain intact; only the private UDF allocations are wiped.
        nested=bytearray(mirrored)
        set_free(nested,[(18,14),(40,5)])
        bridge_image.write_bytes(nested)
        run(editor,bridge_image,'batch','mkdir','FOLDER','mkdir','FOLDER/SUB',
            'add','FOLDER/SUB/NEW.BIN',replacement)
        nested=bytearray(bridge_image.read_bytes())
        assert read_image(bridge_image)=={'SPARE.BIN':b'I'*B,'FOLDER/':None,
            'FOLDER/SUB/':None,'FOLDER/SUB/NEW.BIN':payload_bytes}
        assert struct.unpack_from('<I',nested,562*B+12)[0]==18
        assert struct.unpack_from('<I',nested,563*B+12)[0]==19
        assert struct.unpack_from('<II',nested,564*B+176)==(len(payload_bytes),21)
        initial_nested=set_free(nested,[(21+blocks,32-(21+blocks)),(64,3)])
        bridge_image.write_bytes(nested)
        result=run(editor,bridge_image,'batchcancelstagedfixed','delete','FOLDER',
            'delete','FOLDER/SUB/NEW.BIN',success=False)
        assert result.returncode==3,(result.stdout,result.stderr)
        assert bridge_image.read_bytes()==nested
        run(editor,bridge_image,'batch','delete','FOLDER',
            'delete','FOLDER/SUB/NEW.BIN')
        removed_nested=bridge_image.read_bytes()
        assert len(removed_nested)==len(nested)
        assert read_image(bridge_image)=={'SPARE.BIN':b'I'*B}
        assert removed_nested[562*B:565*B]==bytes(3*B)
        assert removed_nested[565*B:(565+blocks)*B]==nested[565*B:(565+blocks)*B]
        assert struct.unpack_from('<I',removed_nested,lvid+80)[0]==len(initial_nested)+blocks
        assert removed_nested[340*B:345*B]==nested[340*B:345*B]
        for start,end in ((24,27),(280,282),(316,332),(560,562),(565,592)):
            assert removed_nested[start*B:end*B]==nested[start*B:end*B]
        validate_path_tables(bridge_image)
        out=root/f'sparable-shared-recursive-{table_allocator}'
        run(inspector,bridge_image,'--extract',out)
        assert not (out/'FOLDER').exists()
        assert (out/'SPARE.BIN').read_bytes()==b'I'*B

        # Fragmented mirrored creation: the second active spare is
        # physically separate from the first run. The initial in-place
        # plan must retry with a Level-3 optical tree reservation.
        level3=bytearray(mirrored)
        for loc in (280,281):
            p32(level3,loc*B+64,48)
            update_tag(level3,loc*B,72,loc)
        level3[348*B:364*B]=b'Q'*(16*B)
        fragment_body=b''.join(bytes([i+33])*B for i in range(4))+b'LAST'
        replacement.write_bytes(fragment_body)
        no_metadata=bytearray(level3)
        set_free(no_metadata,[(18,3),(48,3)])
        bridge_image.write_bytes(no_metadata)
        run(editor,bridge_image,'add','FRAG.BIN',replacement,success=False)
        assert bridge_image.read_bytes()==no_metadata
        initial_level3=set_free(level3,[(18,3),(40,3),(48,3)])
        bridge_image.write_bytes(level3)
        result=run(editor,bridge_image,'batchcancelstagedfixed','add',
                   'FRAG.BIN',replacement,success=False)
        assert result.returncode==3,(result.stdout,result.stderr)
        assert bridge_image.read_bytes()==level3
        run(editor,bridge_image,'add','FRAG.BIN',replacement)
        created_level3=bridge_image.read_bytes()
        assert len(created_level3)==len(level3)
        new_fe=562*B
        assert struct.unpack_from('<I',created_level3,new_fe+12)[0]==18
        assert struct.unpack_from('<I',created_level3,new_fe+172)[0]==16
        assert struct.unpack_from('<IIII',created_level3,new_fe+176)==(
            3*B,48,B+4,19)
        assert struct.unpack_from('<I',created_level3,lvid+80)[0]==len(initial_level3)-9
        assert struct.unpack_from('<I',created_level3,16*B+158)[0]==340
        assert read_image(bridge_image)=={'SPARE.BIN':b'I'*B,'FRAG.BIN':fragment_body}
        validate_path_tables(bridge_image)
        def optical_sections(raw_image,identifier):
            start,length=struct.unpack_from('<I',raw_image,16*B+158)[0],struct.unpack_from('<I',raw_image,16*B+166)[0]
            at=start*B;end=at+length;sections=[]
            while at<end:
                n=raw_image[at]
                if not n:at=(at//B+1)*B;continue
                rec=raw_image[at:at+n];at+=n
                if rec[33:33+rec[32]]==identifier:
                    sections.append((*struct.unpack_from('<I',rec,2),
                                     struct.unpack_from('<I',rec,10)[0],rec[25]&0x80))
            return sections
        assert optical_sections(created_level3,b'FRAG.BIN;1')==[
            (576,3*B,0x80),(563,B+4,0)]
        out=root/f'sparable-level3-add-{table_allocator}'
        run(inspector,bridge_image,'--extract',out)
        assert (out/'FRAG.BIN').read_bytes()==fragment_body
        assert (out/'SPARE.BIN').read_bytes()==b'I'*B
        for start,end in ((24,27),(280,282),(316,332),(348,364),(560,562),(579,592)):
            assert created_level3[start*B:end*B]==level3[start*B:end*B]

        # Replacing an existing fragmented shared file needs a fresh
        # optical tree as well. Reserve only three new ordinary sectors
        # and force the new payload into separated active spare runs.
        replace_level3=bytearray(created_level3)
        initial_replace=set_free(replace_level3,[(21,2),(51,1),(64,3)])
        bridge_image.write_bytes(replace_level3)
        replacement_body=b'A'*B+b'B'*B+b'REPLACED'
        replacement.write_bytes(replacement_body)
        result=run(editor,bridge_image,'batchcancelstagedfixed','add',
                   'FRAG.BIN',replacement,success=False)
        assert result.returncode==3,(result.stdout,result.stderr)
        assert bridge_image.read_bytes()==replace_level3
        run(editor,bridge_image,'add','FRAG.BIN',replacement)
        replaced_level3=bridge_image.read_bytes()
        assert struct.unpack_from('<IIII',replaced_level3,new_fe+176)==(
            2*B,21,8,51)
        assert optical_sections(replaced_level3,b'FRAG.BIN;1')==[
            (565,2*B,0x80),(579,8,0)]
        assert struct.unpack_from('<I',replaced_level3,lvid+80)[0]==len(initial_replace)-3-3+5
        assert read_image(bridge_image)=={'SPARE.BIN':b'I'*B,'FRAG.BIN':replacement_body}
        validate_path_tables(bridge_image)
        assert replaced_level3[563*B:565*B]==replace_level3[563*B:565*B]
        assert replaced_level3[576*B:579*B]==replace_level3[576*B:579*B]
        out=root/f'sparable-level3-replace-{table_allocator}'
        run(inspector,bridge_image,'--extract',out)
        assert (out/'FRAG.BIN').read_bytes()==replacement_body

        # Deleting a shared multi-extent record unlinks all ISO records,
        # releases the mapped FE and payload, and preserves old bytes.
        delete_level3=bytearray(replaced_level3)
        initial_delete=set_free(delete_level3,[(72,3)])
        bridge_image.write_bytes(delete_level3)
        result=run(editor,bridge_image,'batchcancelstagedfixed','delete',
                   'FRAG.BIN',success=False)
        assert result.returncode==3,(result.stdout,result.stderr)
        assert bridge_image.read_bytes()==delete_level3
        run(editor,bridge_image,'delete','FRAG.BIN')
        removed_level3=bridge_image.read_bytes()
        assert not optical_sections(removed_level3,b'FRAG.BIN;1')
        assert read_image(bridge_image)=={'SPARE.BIN':b'I'*B}
        assert removed_level3[new_fe:new_fe+B]==bytes(B)
        assert removed_level3[565*B:567*B]==delete_level3[565*B:567*B]
        assert removed_level3[579*B:580*B]==delete_level3[579*B:580*B]
        assert struct.unpack_from('<I',removed_level3,lvid+80)[0]==len(initial_delete)-3+4
        validate_path_tables(bridge_image)
        out=root/f'sparable-level3-delete-{table_allocator}'
        run(inspector,bridge_image,'--extract',out)
        assert not (out/'FRAG.BIN').exists()
        assert (out/'SPARE.BIN').read_bytes()==b'I'*B

        # Reject allocation into a free mapped ICB still named by a
        # dangling deleted FID. Inactive spare space is not capacity.
        dangling=bytearray(raw)
        tomb=fid(316,'OLD.BIN')
        tomb[18]|=4
        update_tag(tomb,0,len(tomb),1)
        payload=fid(302,'hello')+tomb
        globals()['fe'](dangling,301,payload,directory=True)
        set_free(dangling,[(16,1)])
        image.write_bytes(dangling)
        run(editor,image,'add','BLOCKED.BIN',replacement,success=False)
        assert image.read_bytes()==dangling

        # Restore a sufficiently large source for the insufficient-space
        # and corrupt-layout negative cases below.
        replacement.write_bytes(body)
        # Reject a logical AD crossing the end of a redirected packet
        # instead of extending a physical write past its spare pool.
        crossing=bytearray(live)
        p64(crossing,fe+56,B+1);p64(crossing,fe+64,2)
        p32(crossing,fe+176,B+1);p32(crossing,fe+180,31)
        update_tag(crossing,fe,184,2)
        set_free(crossing,[(16,15),(33,7),(48,8),(64,8)])
        contradictory=bytearray(live)
        set_free(contradictory,[(16,24),(48,8),(64,8)])
        for bad in (crossing,contradictory):
            image.write_bytes(bad)
            run(editor,image,'add','hello',replacement,success=False)
            assert image.read_bytes()==bad
        bad_crc=bytearray(raw);bad_crc[281*B+8]^=1
        disagreement=bytearray(raw);p32(disagreement,281*B+52,8)
        update_tag(disagreement,281*B,72,281)
        alias=bytearray(raw)
        for loc in (280,281):
            p32(alias,loc*B+68,560);update_tag(alias,loc*B,72,loc)
        inside=bytearray(raw)
        for loc in (280,281):
            p32(inside,loc*B+60,320);update_tag(inside,loc*B,72,loc)
        for bad in (no_safe,bad_crc,disagreement,alias,inside):
            image.write_bytes(bad)
            run(editor,image,'add','REFUSED.BIN',replacement,success=False)
            assert image.read_bytes()==bad
            assert not list(root.glob('.iso-wcx-edit-*'))


def main(editor,inspector):
    with tempfile.TemporaryDirectory(prefix='iso-wcx-udf-writer-') as temp:
        root=pathlib.Path(temp)
        image=root/'volume.udf'
        replacement=root/'replacement.bin'
        out=root/'extract'
        # Recognized Type-2 maps must produce specific diagnostics and
        # preserve the entire image. No Type-1 fallback may mutate them.
        from test_images import udf_vat_image, udf_sparable_image, udf_metadata_image
        for family,builder in (
            ('UDF VAT virtual partition',udf_vat_image),
            ('UDF Sparable Partition',udf_sparable_image),
            ('UDF Metadata Partition',udf_metadata_image)):
            raw=builder()
            raw[19*B+1:19*B+6]=b'NSR03'
            image.write_bytes(raw)
            replacement.write_bytes(b'new content')
            for arguments in (('add','hello',replacement),('delete','hello'),
                              ('mkdir','NEW')):
                result=run(editor,image,*arguments,success=False)
                detail=(result.stdout+result.stderr).decode(errors='replace')
                assert family in detail, detail
                assert image.read_bytes()==raw
                assert not list(root.glob('.iso-wcx-edit-*'))
        test_sparable_identity_writer(editor,inspector,root,image,replacement)
        test_vat_append(editor,inspector,root,image,replacement)
        test_vat_external(editor,inspector,root,image,replacement)
        test_vat_root_mutations(editor,inspector,root,image,replacement)
        test_vat_nested(editor,inspector,root,image,replacement)
        test_vat_batch(editor,inspector,root,image,replacement)
        test_vat_large_directories(editor,inspector,root,image,replacement)
        test_vat_recursive(editor,inspector,root,image,replacement)
        test_vat_150(editor,inspector,root,image,replacement)
        test_vat_bridge(editor,inspector,root,image,replacement)
        test_vat_shared_bridge(editor,inspector,root,image,replacement)
        test_vat_partial_partitioned_transactions(editor,inspector,root,image,replacement)
        test_vat_mirrored_tree(editor,inspector,root,image,replacement)
        test_vat_mbr_bridge(editor,inspector,root,image,replacement)
        test_vat_gpt_bridge(editor,inspector,root,image,replacement)
        cases=[
            ('embedded',False,False,b'EXTENDED UDF FILE CONTENT', 'hello'),
            ('embedded',False,False,b'hi', 'hello'),
            ('embedded',False,False,b'', 'hello'),
            ('short',False,False,b'S'*100, 'hello'),
            ('short',False,False,b'XY', 'hello'),
            ('embedded',True,False,b'NESTED DATA WRITTEN', 'docs/inner'),
            ('embedded',True,True,b'EFE NESTED WRITTEN', 'docs/inner'),
            ('embedded',False,True,b'EXTENDED FE', 'hello'),
        ]
        for case,(layout,nested,efe,data,path) in enumerate(cases):
            image.write_bytes(base_image(layout=layout,nested=nested,efe=efe))
            replacement.write_bytes(data)
            before=image.read_bytes()
            run(editor,image,'add',path,replacement)
            assert image.read_bytes()!=before,(case,'unexpected unchanged')
            assert len(image.read_bytes())==len(before),'image size changed'
            assert image.read_bytes()[:16*B]==before[:16*B],'system area modified'
            out=root/f'readback-{case}'
            check_disc(inspector,image,out)
            assert (out/path).read_bytes()==data,(case,path)
            if nested:
                assert (out/'hello').read_bytes()==b'world'
            # UDF-only material should also work with an .iso extension,
            # detected by contents rather than filename.
            if case==0:
                via_iso=root/'udf_only.iso'
                via_iso.write_bytes(base_image())
                run(editor,via_iso,'add',path,replacement)
                other=root/'udf_iso_readback'
                check_disc(inspector,via_iso,other)
                assert (other/path).read_bytes()==data
        # A 4096-byte LVD long_ad is a two-sector FSD sequence, not
        # a 4096-byte File Set Descriptor. Both sectors must be protected.
        for tail in ('zero', 'terminator'):
            original = fsd_two_sector_image(tail=tail)
            image.write_bytes(original)
            replacement.write_bytes(b'4096-byte FSD sequence works')
            run(editor, image, 'add', 'hello', replacement)
            changed = image.read_bytes()
            assert changed != original, ('two-sector edit missing', tail)
            assert changed[340*B:342*B] == original[340*B:342*B], (
                'FSD terminator/padding overwritten', tail)
            out = root / f'fsd-4096-{tail}'
            check_disc(inspector, image, out)
            assert (out / 'hello').read_bytes() == replacement.read_bytes(), tail

        for nested in (False,True):
            image.write_bytes(base_image(nested=nested))
            original=image.read_bytes()
            name='docs/inner' if nested else 'hello'
            run(editor,image,'delete',name)
            after=image.read_bytes()
            assert after!=original
            out=root/f'deleted-{nested}'
            check_disc(inspector,image,out)
            assert not (out/name).exists(),'UDF deleted FID still exposed'
            if nested:
                assert (out/'hello').read_bytes()==b'world'
        def refuse(*, operation='add',name='hello',payload=b'A'*2000,
                   layout='embedded',nested=False,corrupt=False,overlap=False,
                   vrs=True):
            image.write_bytes(base_image(layout=layout,nested=nested,
                                         overlap=overlap))
            current=bytearray(image.read_bytes())
            if corrupt:
                p16(current,302*B+10,8)
                p16(current,302*B+8,0xDEAD)  # invalid descriptor CRC
                checksum(current,302*B)
            if not vrs:
                current[19*B+1:19*B+6]=bytes(5)
            image.write_bytes(current)
            replacement.write_bytes(payload)
            arguments=[image,operation,name]
            if operation not in ('delete','mkdir'):
                arguments.append(replacement)
            run(editor,*arguments,success=False)
            assert image.read_bytes()==current,'rejected mutation changed original'
            assert not list(root.glob('.iso-wcx-edit-*')),'edit temporary leaked'
        refuse(payload=b'Z'*1900) # beyond original embedded allocation
        refuse(layout='short',payload=b'X'*3000)
        refuse(name='missing',payload=b'new')
        refuse(operation='mkdir',name='new_folder')
        # Customer AOMEI-style type-1 Partition Descriptor: access type 1
        # (read-only), no bitmap, no Unallocated Space Table. This permits
        # existing equal-length payload patches but NEVER new UDF allocation.
        # Give an actionable reason rather than asking for a nonexistent
        # bitmap which would contradict the on-disk access policy.
        readonly=bytearray(base_image())
        p32(readonly,260*B+184,1)
        checksum(readonly,260*B)
        image.write_bytes(readonly)
        replacement.write_bytes(b'CANNOT-ALLOCATE')
        rejected=run(editor,image,'add','NEW.TXT',replacement,success=False)
        message=(rejected.stdout+rejected.stderr).decode(errors='replace')
        assert 'read-only' in message and 'access type 1' in message, message
        assert image.read_bytes()==readonly
        assert not list(root.glob('.iso-wcx-edit-*'))
        # Read-only access-type metadata does not prevent a same-size
        # ISO-file payload patch in a fully staged byte-preserving workflow.
        # The existing UDF file's sector accounting is never changed.
        replacement.write_bytes(b'RENEW')
        run(editor,image,'add','hello',replacement)
        assert image.read_bytes()[302*B+176:302*B+181]==b'RENEW'
        refuse(operation='add',name='docs/inner',payload=b'abc')
        refuse(layout='short',overlap=True,payload=b'S'*10)
        refuse(corrupt=True,payload=b'updated')
        refuse(vrs=False,payload=b'updated')
        refuse(operation='cancel',name='hello',payload=b'updated')

        # A multi-block FSD extent may contain only a terminating
        # descriptor or all-zero padding. Never mistake an extra FSD,
        # arbitrary data or an out-of-partition extent for free space.
        for tail in ('garbage', 'duplicate-fsd'):
            current = fsd_two_sector_image(tail=tail)
            image.write_bytes(current)
            replacement.write_bytes(b'rejected')
            result = run(editor, image, 'add', 'hello', replacement,
                         success=False)
            detail = (result.stdout + result.stderr).decode(errors='replace')
            assert 'file-set sequence tail' in detail, (tail, detail)
            assert image.read_bytes() == current, ('bad FSD changed', tail)
            assert not list(root.glob('.iso-wcx-edit-*')), tail
        current = fsd_two_sector_image()
        p32(current, 261*B+252, 249)  # last partition block, needs two
        checksum(current, 261*B)
        image.write_bytes(current)
        result = run(editor, image, 'add', 'hello', replacement, success=False)
        detail = (result.stdout + result.stderr).decode(errors='replace')
        assert 'file-set sequence exceeds Type-1 partition' in detail, detail
        assert image.read_bytes() == current
        assert not list(root.glob('.iso-wcx-edit-*'))

        # A malformed or non-Type-1 LVD long_ad must not be interpreted
        # as an arbitrary physical FSD sector. The diagnostic must identify
        # the exact unsupported field without changing the image.
        for field,value,reason in (
            ('extent_type',0x40000200,'file-set extent type (type=1'),
            ('extent_size',320,'file-set descriptor length (bytes=320'),
            ('partition_reference',1,'file-set partition reference (number=1'),
        ):
            current=bytearray(base_image())
            lvd=261*B
            if field=='partition_reference':
                p16(current,lvd+256,value)
            else:
                p32(current,lvd+248,value)
            checksum(current,lvd)
            image.write_bytes(current)
            replacement.write_bytes(b'changed')
            result=run(editor,image,'add','hello',replacement,success=False)
            details=(result.stdout+result.stderr).decode(errors='replace')
            assert reason in details,(field,details)
            assert image.read_bytes()==current,('FSD rejection changed image',field)
            assert not list(root.glob('.iso-wcx-edit-*')),(
                'FSD rejection leaked staging',field)

        print('PASS: UDF Type-1 FE/EFE, inline & shortAD growth/shrink, nested '
              'paths, FID deletions, both .udf/.iso dispatch, rejection rollback')

if __name__=='__main__':
    main(*sys.argv[1:3])
