import json, sys, struct
sys.path.insert(0, sys.argv[1] + "/sdk/tools")
import dsformat as ds
docs = sys.argv[1] + "/docs/format-samples/"
e = json.load(open(docs + "expected.json"))
out = []
names = ["sample-12000.dsa", "sample-8000.dsa", "sample-adpcm-8000.dsa", "sample-pcm16.dsa", "sample-adpcm.dsa"]
for n, name in enumerate(names):
    f = ds.read_asset(open(docs + name, "rb").read()); d = f["data"]
    rate, count, offset, enc, _ = struct.unpack_from(ds.SAMPLE_HEADER, d)
    payload = d[offset:]
    samples = e[name]["samples"]
    once = e[name].get("played_once", samples); looped = e[name].get("played_looped", samples + samples[:5])
    out.append(f"static const uint32_t Data{n}[] = {{ {', '.join(str(x) for x in struct.unpack(f'<{(len(payload)+3)//4}I', payload.ljust((len(payload)+3)//4*4, bytes(1))))} }};")
    out.append(f"static const int32_t Once{n}[] = {{ {', '.join(map(str, once))} }};")
    out.append(f"static const int32_t Looped{n}[] = {{ {', '.join(map(str, looped))} }};")
out.append("static const Case Cases[] = {")
for n, name in enumerate(names):
    f = ds.read_asset(open(docs + name, "rb").read()); rate, count, offset, enc, _ = struct.unpack_from(ds.SAMPLE_HEADER, f["data"])
    out.append(f'    {{ "{name}", Data{n}, {count}, {enc}, {rate}, Once{n}, sizeof(Once{n})/4, Looped{n}, sizeof(Looped{n})/4 }},')
out.append("};")
open("cases.h", "w").write("\n".join(out) + "\n")
