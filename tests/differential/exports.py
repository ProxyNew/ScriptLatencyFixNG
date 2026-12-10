# exports.py <base dll> <new dll>: the export names and SKSEPlugin_Version's bytes (the plugin name aside) must match
import struct, sys
def load(path):
    d = open(path, 'rb').read()
    pe = struct.unpack_from('<I', d, 0x3C)[0]
    nsec = struct.unpack_from('<H', d, pe + 6)[0]
    opt = pe + 24
    optsize = struct.unpack_from('<H', d, pe + 20)[0]
    exp_rva = struct.unpack_from('<I', d, opt + 112)[0]
    secs = [struct.unpack_from('<8sIIII', d, opt + optsize + i * 40) for i in range(nsec)]
    def off(rva):
        for name, vsize, va, rsize, raw in secs:
            if va <= rva < va + max(vsize, rsize): return raw + rva - va
        raise ValueError(hex(rva))
    e = off(exp_rva)
    nfun, nname, afun, aname, aord = struct.unpack_from('<IIIII', d, e + 20)
    out = {}
    for i in range(nname):
        n = off(struct.unpack_from('<I', d, off(aname) + i * 4)[0])
        name = d[n:d.index(b'\0', n)].decode()
        o = struct.unpack_from('<H', d, off(aord) + i * 2)[0]
        rva = struct.unpack_from('<I', d, off(afun) + o * 4)[0]
        out[name] = d[off(rva):off(rva) + 848] if name == 'SKSEPlugin_Version' else None
    return out
a, b = load(sys.argv[1]), load(sys.argv[2])
va, vb = a['SKSEPlugin_Version'], b['SKSEPlugin_Version']
name = lambda v: v[8:264].rstrip(b'\0').decode()
same = sorted(a) == sorted(b) and va[:8] == vb[:8] and va[264:] == vb[264:]
print('exports:', 'same' if same else 'DIFFER', sorted(b), '| plugin name', name(va), '->', name(vb), '| version',
      struct.unpack_from('<I', vb, 4)[0] >> 16, '| compatible', [hex(x) for x in struct.unpack_from('<16I', vb, 776) if x])
sys.exit(0 if same else 1)
