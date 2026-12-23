"""The firmware's asset memory need against dsformat.asset_memory(). Run in the build folder, after rule/gen.py."""
import json, os, subprocess, sys
fixtures = json.load(open("rule/cases.json")); cases, types = fixtures["cases"], fixtures["types"]; bad = 0
up = lambda i: i.split(".")[1].upper()
for name, c in cases.items():
    args = [f"S:{up(i)}:{i}:{types[i]}" for i in c["shared"]] + [f"P:{up(i)}" for i in c["private"]]
    r = subprocess.run([os.path.abspath("rule/test_rule.exe"), str(c["need"])] + args, capture_output=True, text=True)
    print(f"  {name} ({c['streamed']} streamed):", r.stdout.strip(), r.stderr.strip()); bad += r.returncode != 0
print("memory rule:", "firmware and dsformat agree" if not bad else f"{bad} DISAGREE")
sys.exit(bad != 0)
