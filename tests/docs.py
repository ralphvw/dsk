"""Every option, command and variable dsk has must be in docs/usage.md."""

import re
import subprocess
import sys

dsk, commands_c, usage_md = sys.argv[1:4]
doc = open(usage_md).read()
help_text = subprocess.run([dsk, "--help"], capture_output=True, text=True, check=True).stdout

wanted = set(re.findall(r"(?<![\w-])--?[a-z][\w-]*", help_text.split("environment:")[0]))
wanted |= set(re.findall(r"\b(?:DEEPSEEK|DSK)_[A-Z_]+\b", help_text))
for name, alias in re.findall(r'\{CMD_\w+,\s*"(\w+)",\s*(?:"(\w+)"|NULL)', open(commands_c).read()):
    wanted.add("/" + name)
    if alias:
        wanted.add("/" + alias)

missing = sorted(w for w in wanted if not re.search(r"`" + re.escape(w) + r"\b", doc))
if missing:
    print("docs/usage.md doesn't mention: " + ", ".join(missing))
    sys.exit(1)
print(f"docs/usage.md covers all {len(wanted)} options, commands and variables")
