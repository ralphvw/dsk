"""End-to-end tests: run the real dsk binary against a local mock of the DeepSeek API.

The mock serves /<scenario>/chat/completions, so each case points DEEPSEEK_BASE_URL
at its own scenario. Every request is validated the way the real API would.
"""

import json
import os
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

KEY = "test-key"
hits = {}


def chunk(delta=None, finish=None, usage=None):
    body = {"choices": [{"index": 0, "delta": delta or {}, "finish_reason": finish}],
            "usage": usage}
    return "data: " + json.dumps(body) + "\n\n"


USAGE = {"prompt_tokens": 9, "completion_tokens": 12, "prompt_cache_hit_tokens": 0,
         "prompt_cache_miss_tokens": 9, "completion_tokens_details": {"reasoning_tokens": 4}}


class Mock(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.0"  # stream until close, like a proxy would

    def log_message(self, *args):
        pass

    def send(self, status, body, ctype="application/json"):
        self.send_response(status)
        self.send_header("Content-Type", ctype)
        self.end_headers()
        self.wfile.write(body.encode())

    def stream(self, parts, delay=0.0):
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()
        for p in parts:
            self.wfile.write(p.encode())
            self.wfile.flush()
            if delay:
                time.sleep(delay)

    def do_POST(self):
        scenario, _, rest = self.path.strip("/").partition("/")
        hits[scenario] = hits.get(scenario, 0) + 1
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        if rest != "chat/completions":
            return self.send(404, '{"error":{"message":"no such route"}}')
        if self.headers.get("Authorization") != f"Bearer {KEY}":
            return self.send(401, '{"error":{"message":"Authentication Fails, '
                                  'Your api key is invalid","type":"authentication_error"}}')
        problems = []
        if body.get("stream") is not True:
            problems.append("stream must be true")
        if body.get("stream_options") != {"include_usage": True}:
            problems.append("missing stream_options.include_usage")
        msgs = body.get("messages") or []
        if not msgs or msgs[-1]["role"] not in ("user", "tool"):
            problems.append("last message must be from the user or a tool")
        if msgs and msgs[0]["role"] != "system":
            problems.append("the first message should be the system prompt")
        names = [t["function"]["name"] for t in body.get("tools", [])]
        if sorted(names) != ["bash", "edit_file", "glob", "grep", "read_file", "write_file"]:
            problems.append(f"unexpected tools {names}")
        problems += check_tool_turns(msgs)
        if problems:
            return self.send(400, json.dumps({"error": {"message": "; ".join(problems)}}))
        getattr(self, "scenario_" + scenario)(body)

    def scenario_ok(self, body):
        prompt = body["messages"][-1]["content"]
        text = chunk({"role": "assistant", "content": ""})
        text += ": keep-alive\n\n"
        text += chunk({"reasoning_content": "Thinking about it."})
        text += chunk({"content": "You said: "})
        text += chunk({"content": prompt})
        text += chunk({"content": ""}, "stop", USAGE) + "data: [DONE]\n\n"
        # split mid-line, so the client has to reassemble events across reads
        self.stream([text[i:i + 37] for i in range(0, len(text), 37)], delay=0.002)

    def scenario_params(self, body):
        echo = f"{body['model']} {body.get('thinking')} {body.get('reasoning_effort')}"
        self.stream([chunk({"content": echo}), chunk({}, "stop", USAGE), "data: [DONE]\n\n"])

    def scenario_flaky(self, body):
        if hits["flaky"] == 1:
            return self.send(503, '{"error":{"message":"Server overloaded"}}')
        self.scenario_ok(body)

    def scenario_cut(self, body):
        self.stream([chunk({"content": "half an ans"})])  # then hang up

    def scenario_slow(self, body):
        self.stream([": waiting\n\n"] * 3 + [chunk({"content": "patience"}),
                                            chunk({}, "stop", USAGE), "data: [DONE]\n\n"],
                    delay=0.4)

    def scenario_escape(self, body):
        self.stream([chunk({"content": "before \x1b[31mred\x1b]52;c;eA==\x07 after"}),
                     chunk({}, "stop", USAGE), "data: [DONE]\n\n"])

    # ---- tools: the first request asks for a call, the second answers with what came back

    def ask_tool(self, name, args, reasoning="I should look."):
        args = json.dumps(args)
        parts = [chunk({"role": "assistant", "content": "", "reasoning_content": reasoning}),
                 chunk({"tool_calls": [{"index": 0, "id": "call_1", "type": "function",
                                        "function": {"name": name, "arguments": ""}}]})]
        parts += [chunk({"tool_calls": [{"index": 0, "function": {"arguments": args[i:i + 7]}}]})
                  for i in range(0, len(args), 7)]
        parts += [chunk({}, "tool_calls", USAGE), "data: [DONE]\n\n"]
        self.stream(parts)

    def echo_tool_result(self, body):
        result = body["messages"][-1]["content"]
        self.stream([chunk({"content": "tool said: " + result}), chunk({}, "stop", USAGE),
                     "data: [DONE]\n\n"])

    def tool_round(self, body, name, args):
        if body["messages"][-1]["role"] == "tool":
            self.echo_tool_result(body)
        else:
            self.ask_tool(name, args)

    def scenario_read(self, body):
        self.tool_round(body, "read_file", {"path": "hello.txt"})

    def scenario_edit(self, body):
        self.tool_round(body, "edit_file",
                        {"path": "notes.txt", "old_string": "draft", "new_string": "final"})

    def scenario_shell(self, body):
        self.tool_round(body, "bash", {"command": "echo from-shell; exit 4"})

    def scenario_badtool(self, body):
        self.tool_round(body, "teleport", {})

    def scenario_two(self, body):
        """Two calls in one reply, then two more rounds: the loop keeps going."""
        tools = [m for m in body["messages"] if m["role"] == "tool"]
        if len(tools) == 0:
            parts = [chunk({"tool_calls": [
                {"index": 0, "id": "a", "type": "function",
                 "function": {"name": "glob", "arguments": '{"pattern":"*.txt"}'}},
                {"index": 1, "id": "b", "type": "function",
                 "function": {"name": "read_file", "arguments": '{"path":"hello.txt"}'}}]}),
                chunk({}, "tool_calls", USAGE), "data: [DONE]\n\n"]
            self.stream(parts)
        elif len(tools) == 2:
            self.ask_tool("grep", {"pattern": "hel+o"})
        else:
            self.stream([chunk({"content": f"done after {len(tools)} results"}),
                         chunk({}, "stop", USAGE), "data: [DONE]\n\n"])

    def scenario_long(self, body):
        self.stream([chunk({"content": "cut"}), chunk({}, "length", USAGE), "data: [DONE]\n\n"])

    def say(self, text):
        self.stream([chunk({"content": text}), chunk({}, "stop", USAGE), "data: [DONE]\n\n"])

    def scenario_memory(self, body):
        """Says what it remembers: every user message so far, in order."""
        msgs = body["messages"]
        users = [m["content"] for m in msgs if m["role"] == "user"]
        replied = sum(1 for m in msgs if m["role"] == "assistant")
        self.say(f"I see {len(users)}: {' | '.join(users)} ({replied} replies)")

    def scenario_overflow(self, body):
        """Overflows on the second request of a tool turn, until the conversation is summarized."""
        msgs = body["messages"]
        last = msgs[-1]
        if last["role"] == "user" and "write a summary of this conversation" in last["content"]:
            seen = [m["role"] for m in msgs[1:-1]]
            return self.say(f"SUMMARY-OK of {','.join(seen)}")
        if "SUMMARY-OK" in msgs[0]["content"]:
            after = [m["role"] + (":nudge" if "compacted while you were working" in
                                  (m.get("content") or "") else "") for m in msgs[1:]]
            return self.say("continued from the summary; then " + ",".join(after))
        if any(m["role"] == "tool" for m in msgs):
            return self.send(400, json.dumps({"error": {"message": "This model's maximum "
                             "context length is 1000000 tokens. However, you requested 1300000 "
                             "tokens. Please reduce the length of the messages.",
                             "type": "invalid_request_error"}}))
        self.ask_tool("read_file", {"path": "hello.txt"})


def check_tool_turns(msgs):
    """Every tool call must be answered, and thinking must be sent back alongside tools."""
    problems = []
    for i, m in enumerate(msgs):
        if m["role"] != "assistant" or not m.get("tool_calls"):
            continue
        if "reasoning_content" not in m:
            problems.append("reasoning_content missing from an assistant message with tools")
        ids = [c["id"] for c in m["tool_calls"]]
        answered = [r.get("tool_call_id") for r in msgs[i + 1:i + 1 + len(ids)]
                    if r["role"] == "tool"]
        if answered != ids:
            problems.append(f"tool calls {ids} answered by {answered}")
    return problems


def main():
    dsk = os.path.abspath(sys.argv[1])
    home_dir = tempfile.TemporaryDirectory()
    home = home_dir.name
    server = ThreadingHTTPServer(("127.0.0.1", 0), Mock)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    base = f"http://127.0.0.1:{server.server_port}"
    failures = 0

    def run(name, scenario, args, expect_code, out=None, err=None, key=KEY, stdin=None,
            cwd=None, out_has=None, check=None, config_home=None):
        nonlocal failures
        env = {"PATH": "/usr/bin:/bin", "DEEPSEEK_BASE_URL": f"{base}/{scenario}",
               "DSK_HOME": home}
        if config_home:
            env["XDG_CONFIG_HOME"] = config_home
        if key:
            env["DEEPSEEK_API_KEY"] = key
        p = subprocess.run([dsk, *args], input=stdin, capture_output=True, text=True,
                           env=env, timeout=30, cwd=cwd)
        problems = []
        if p.returncode != expect_code:
            problems.append(f"exit {p.returncode}, wanted {expect_code}")
        if out is not None and p.stdout != out:
            problems.append(f"stdout {p.stdout!r}, wanted {out!r}")
        for needle in out_has or []:
            if needle not in p.stdout:
                problems.append(f"stdout lacks {needle!r}: {p.stdout!r} / {p.stderr!r}")
        if check and not check():
            problems.append("the check after running failed")
        for needle in err or []:
            if needle not in p.stderr:
                problems.append(f"stderr lacks {needle!r}: {p.stderr!r}")
        if "not saved" in p.stderr:
            problems.append(f"the session wasn't saved: {p.stderr!r}")
        if problems:
            failures += 1
            print(f"FAIL {name}: " + "; ".join(problems))
        else:
            print(f"ok   {name}")
        return p

    run("streams an answer", "ok", ["-p", "héllo 🐋"], 0, out="You said: héllo 🐋\n")
    run("verbose shows thinking and usage", "ok", ["-p", "x", "-v"], 0, out="You said: x\n",
        err=["Thinking about it.", "9 in (0 cached)", "12 out (4 thinking)", "$"])
    run("reads the prompt from stdin", "ok", [], 0, out="You said: piped\n", stdin="piped")
    run("sends model and thinking options", "params",
        ["-p", "x", "-m", "deepseek-v4-pro", "--no-think", "--effort", "low"], 0,
        out="deepseek-v4-pro {'type': 'disabled'} low\n")
    run("retries a 503 once", "flaky", ["-p", "again"], 0, out="You said: again\n",
        err=["retrying in", "attempt 2 of 4"])
    run("reports a bad key without retrying", "ok", ["-p", "x"], 1, out="",
        err=["API key", "401", "Authentication Fails"], key="wrong")
    run("needs a key", "ok", ["-p", "x"], 1, err=["DEEPSEEK_API_KEY"], key=None)

    with tempfile.TemporaryDirectory() as cfg:
        dsk_dir = os.path.join(cfg, "dsk")
        config_file = os.path.join(dsk_dir, "config")

        def put_config(text, mode=0o600):
            os.makedirs(dsk_dir, exist_ok=True)
            with open(config_file, "w") as f:
                f.write(text)
            os.chmod(config_file, mode)

        put_config(f"DEEPSEEK_API_KEY={KEY}\n")
        run("uses the key saved in the config file", "ok", ["-p", "from config"], 0,
            out="You said: from config\n", key=None, config_home=cfg)
        put_config("DEEPSEEK_API_KEY=wrong\n")
        run("the environment key wins over the config file", "ok", ["-p", "from env"], 0,
            out="You said: from env\n", config_home=cfg)
        put_config(f"DEEPSEEK_API_KEY={KEY}\n", 0o644)
        run("ignores a config file other users can read", "ok", ["-p", "x"], 1,
            key=None, config_home=cfg, err=["DEEPSEEK_API_KEY"])
    run("keeps partial output when the stream is cut", "cut", ["-p", "x"], 1,
        out="half an ans\n", err=["ended early"])
    run("waits through keep-alives", "slow", ["-p", "x"], 0, out="patience\n")
    run("strips terminal escapes from answers", "escape", ["-p", "x"], 0,
        out="before \ufffd[31mred\ufffd]52;c;eA==\ufffd after\n")
    run("warns when the reply hits the length limit", "long", ["-p", "x"], 0, out="cut\n",
        err=["stopped early (length)"])

    with tempfile.TemporaryDirectory() as work:
        def write(name, text):
            with open(os.path.join(work, name), "w") as f:
                f.write(text)

        def read(name):
            with open(os.path.join(work, name)) as f:
                return f.read()

        write("hello.txt", "hello from a file\n")
        run("reads a file when the model asks", "read", ["-p", "what's in it?"], 0, cwd=work,
            out_has=["tool said: ", "1\thello from a file"], err=["Read", "hello.txt", "1 line"])
        write("notes.txt", "a draft\n")
        run("refuses edits without --yes", "edit", ["-p", "fix it"], 0, cwd=work,
            out_has=["tool said: Not allowed"], err=["Edit", "notes.txt", "not allowed"],
            check=lambda: read("notes.txt") == "a draft\n")
        run("edits with --yes", "edit", ["-p", "fix it", "--yes"], 0, cwd=work,
            out_has=["tool said: Edited notes.txt"], err=["+1 −1"],
            check=lambda: read("notes.txt") == "a final\n")
        run("runs commands with --yes", "shell", ["-p", "go", "-y"], 0, cwd=work,
            out_has=["tool said: from-shell", "Exit code: 4"], err=["Run", "exit 4"])
        run("--auto is --yes", "shell", ["-p", "go", "--auto"], 0, cwd=work,
            out_has=["tool said: from-shell"])
        run("tells the model about a tool that doesn't exist", "badtool", ["-p", "go"], 0,
            cwd=work, out_has=["tool said: There is no tool named"])
        run("keeps going over several rounds of tools", "two", ["-p", "go", "-v"], 0, cwd=work,
            out_has=["done after 3 results"], err=["Find", "Read", "Search", "36 out"])

    with tempfile.TemporaryDirectory() as work:
        def sessions():
            """This folder's sessions: they're kept per project, /a/b in -a-b."""
            project = os.path.join(home, "sessions", os.path.realpath(work).replace("/", "-"))
            if not os.path.isdir(project):
                return []
            return [os.path.join(project, f) for f in os.listdir(project) if f.endswith(".jsonl")]

        run("has nothing to continue in a new folder", "memory", ["-c", "-p", "x"], 1, cwd=work,
            err=["no earlier conversation"])
        first = run("saves the conversation", "memory", ["-p", "first", "-v"], 0, cwd=work,
                    out="I see 1: first (0 replies)\n",
                    check=lambda: len(sessions()) == 1 and
                    oct(os.stat(sessions()[0]).st_mode & 0o777) == "0o600")
        run("continues the latest one with -c", "memory", ["-c", "-p", "second"], 0, cwd=work,
            out="I see 2: first | second (1 replies)\n", check=lambda: len(sessions()) == 1)
        sid = first.stderr.strip().splitlines()[-1]
        run("resumes one by id with -r", "memory", ["-r", sid[:-2], "-p", "third"], 0, cwd=work,
            out="I see 3: first | second | third (2 replies)\n")
        run("starts a new one without flags", "memory", ["-p", "fresh"], 0, cwd=work,
            out="I see 1: fresh (0 replies)\n", check=lambda: len(sessions()) == 2)
        run("says when there's no such session", "memory", ["-r", "nope", "-p", "x"], 1,
            cwd=work, err=["no session \"nope\""])
        with open(sessions()[0], "a") as f:
            f.write('{"type":"message","role":"user","content":"torn')  # a crash mid-write
        run("survives a torn last line", "memory", ["-r", sid, "-p", "fourth"], 0, cwd=work,
            out_has=["I see 4: first | second | third | fourth"])

    with tempfile.TemporaryDirectory() as work:
        with open(os.path.join(work, "hello.txt"), "w") as f:
            f.write("hi\n")
        run("summarizes and carries on when the context overflows", "overflow", ["-p", "look"], 0,
            cwd=work, err=["summarizing it first"],
            out_has=["continued from the summary; then user:nudge"])
        run("keeps the summary for next time", "overflow", ["-c", "-p", "more"], 0, cwd=work,
            out_has=["continued from the summary; then user:nudge,assistant,user"])

    server.shutdown()
    home_dir.cleanup()
    if hits.get("flaky") != 2:
        failures += 1
        print(f"FAIL flaky scenario saw {hits.get('flaky')} requests, wanted 2")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
