#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import argparse
import json
import runpy
import subprocess
import tempfile

from contextlib import contextmanager
from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


@contextmanager
def open_containers(webdriver_binary, directory):
    process, port = helpers["launch_webdriver"](webdriver_binary, "--headless", "--profile-path", directory)
    session = None
    try:
        session = helpers["create_session"](port)

        def command(path, body):
            status, payload, raw = helpers["request"](port, "POST", f"/session/{session}/{path}", body)
            assert status == 200, raw
            return payload["value"]

        def script(source, *args):
            return command("execute/sync", {"script": source, "args": list(args)})

        command("url", {"url": "about:containers"})
        script("""
            window.nextMessage = name => new Promise(resolve => {
                document.addEventListener("WebUIMessage", function listener(event) {
                    if (event.detail.name !== name) return;
                    document.removeEventListener("WebUIMessage", listener);
                    resolve(event.detail.data);
                });
            });
            window.rows = () => [...document.querySelectorAll(".row")];
            if (document.querySelector("#new").hidden) return nextMessage("loadContainers");
        """)
        yield script
    finally:
        try:
            if session is not None:
                helpers["request"](port, "DELETE", f"/session/{session}")
        finally:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()


def v8_edit_and_reorder_keep_container_ids(webdriver_binary):
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "config" / "Containers.json"
        with open_containers(webdriver_binary, directory) as script:
            original = json.loads(path.read_text())["containers"]
            assert script("return rows().map(row => row.dataset.id)") == [entry["id"] for entry in original]
            assert script('return rows()[0].querySelector(".up").disabled')
            assert script('return rows().at(-1).querySelector(".down").disabled')
            assert script('return document.querySelectorAll("#icon option").length') == 13
            assert script('return document.querySelectorAll("#color option").length') == 9

            def save(name, color, icon, isolated):
                assert script("""
                    const saved = nextMessage("containerSaved");
                    document.querySelector("#name").value = arguments[0];
                    document.querySelector("#color").value = arguments[1];
                    document.querySelector("#icon").value = arguments[2];
                    document.querySelector("#isolated").checked = arguments[3];
                    document.querySelector("#save").click();
                    return saved;
                """, name, color, icon, isolated)
                assert not script('return document.querySelector("dialog").open')

            script('document.querySelector("#new").click()')
            save("Travel <b>plans</b>", "purple", "vacation", True)
            assert script('return rows().at(-1).querySelector(".name").textContent') == "Travel <b>plans</b>"
            created = json.loads(path.read_text())["containers"][-1]
            assert created["id"] not in {entry["id"] for entry in original}
            assert created["is_isolated"] is True
            script('rows().at(-1).querySelector(".edit").click()')
            assert script("""
                return ["name", "color", "icon"].map(id => document.getElementById(id).value)
                    .concat(document.querySelector("#isolated").checked);
            """) == ["Travel <b>plans</b>", "purple", "vacation", True]
            save("Garden", "turquoise", "tree", False)
            edited = dict(created, name="Garden", color="turquoise", icon="tree", is_isolated=False)
            assert json.loads(path.read_text())["containers"] == [*original, edited]

            assert script("""
                const moved = nextMessage("containerMoved");
                rows().at(-1).querySelector(".up").click();
                return moved;
            """)
            expected = [*original[:-1], edited, original[-1]]
            assert json.loads(path.read_text())["containers"] == expected
            assert script("return rows().map(row => row.dataset.id)") == [entry["id"] for entry in expected]

            for changes in ({"color": "unknown"}, {"icon": 1}, {"id": None}, {"name": " "}, {"is_isolated": 1}):
                assert not script("""
                    const saved = nextMessage("containerSaved");
                    ladybird.sendMessage("saveContainer", arguments[0]);
                    return saved;
                """, edited | changes)
            for index in (-1, 1.5, len(expected)):
                assert not script("""
                    const moved = nextMessage("containerMoved");
                    ladybird.sendMessage("moveContainer", { id: arguments[0], index: arguments[1] });
                    return moved;
                """, edited["id"], index)
            assert json.loads(path.read_text())["containers"] == expected

        with open_containers(webdriver_binary, directory) as script:
            assert script("return rows().map(row => row.dataset.id)") == [entry["id"] for entry in expected]
            assert script('return rows().at(-2).querySelector(".name").textContent') == "Garden"


def v14_read_only_registry_disables_edits(webdriver_binary):
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "config" / "Containers.json"
        with open_containers(webdriver_binary, directory) as script:
            script('rows()[0].querySelector(".edit").click()')
            # A different browser damaged the file after this one loaded it.
            path.write_text("broken")
            assert not script("""
                const saved = nextMessage("containerSaved");
                document.querySelector("#name").value = "Unfinished";
                document.querySelector("#save").click();
                return saved;
            """)
            assert script('return document.querySelector("dialog").open && document.querySelector("#save").disabled')
            assert script('return document.querySelector("#name").value') == "Unfinished"
            assert script('return document.querySelector("#save-error").textContent.includes("Containers.json")')
            assert path.read_text() == "broken"

        with open_containers(webdriver_binary, directory) as script:
            assert script('return document.querySelector("#new").disabled')
            assert script('return rows().length === 4 && !document.querySelector(".row button:enabled")')
            assert script('return document.querySelector("#notice").textContent.includes("Containers.json")')
            assert not script("""
                const saved = nextMessage("containerSaved");
                const entry = { name: "Work", color: "blue", icon: "tree", is_isolated: false };
                ladybird.sendMessage("saveContainer", entry);
                return saved;
            """)
            assert path.read_text() == "broken"


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("webdriver_binary")
    binary = parser.parse_args().webdriver_binary
    v8_edit_and_reorder_keep_container_ids(binary)
    v14_read_only_registry_disables_edits(binary)
