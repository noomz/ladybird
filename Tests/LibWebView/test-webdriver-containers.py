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


def v31_editor_keeps_and_checks_the_proxy(webdriver_binary):
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "config" / "Containers.json"

        def save(index, **values):
            return script(
                """
                const [index, values] = arguments;
                const dialog = document.querySelector("dialog");
                if (!dialog.open)
                    (index === null ? document.querySelector("#new") : rows()[index].querySelector(".edit")).click();
                const saved = nextMessage("containerSaved");
                for (const [id, value] of Object.entries(values)) document.getElementById(id).value = value;
                document.querySelector("#save").click();
                return saved;
            """,
                index,
                values,
            )

        def proxies():
            return [entry.get("proxy") for entry in json.loads(path.read_text())["containers"]]

        with open_containers(webdriver_binary, directory) as script:
            assert proxies() == [None] * 4
            assert save(0, proxy=" SOCKS5H://Proxy.Example ")
            assert proxies()[0] == "socks5h://proxy.example:1080"
            assert "socks5h://proxy.example:1080" in script('return rows()[0].querySelector(".description").textContent')

            # Changing something else must not drop the proxy.
            assert save(0, name="Renamed")
            assert proxies()[0] == "socks5h://proxy.example:1080"

            assert not save(0, proxy="http://user:secret@proxy.example:3128")
            assert script('return document.querySelector("dialog").open')
            assert "proxy" in script('return document.querySelector("#save-error").textContent')
            assert "secret" not in path.read_text()
            assert proxies()[0] == "socks5h://proxy.example:1080"

            assert save(0, proxy="")
            assert "proxy" not in json.loads(path.read_text())["containers"][0]

            assert not save(None, name="Travel", proxy="ftp://proxy.example")
            assert save(None, name="Travel", proxy="http://127.0.0.1:3128")
            assert proxies() == [None] * 4 + ["http://127.0.0.1:3128"]


def v34_page_shows_a_temporary_container_and_an_edit_keeps_it_so(webdriver_binary):
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "config" / "Containers.json"

        with open_containers(webdriver_binary, directory) as script:
            assert not script('return rows().some(row => row.textContent.includes("Temporary"))')

        state = json.loads(path.read_text())
        state["containers"][1]["is_temporary"] = True
        path.write_text(json.dumps(state))

        with open_containers(webdriver_binary, directory) as script:
            details = script('return rows().map(row => row.querySelector(".description").textContent)')
            assert ["Temporary" in detail for detail in details] == [False, True, False, False]
            assert script("""
                rows()[1].querySelector(".edit").click();
                const saved = nextMessage("containerSaved");
                document.querySelector("#name").value = "Renamed";
                document.querySelector("#save").click();
                return saved;
            """)
            edited = json.loads(path.read_text())["containers"][1]
            assert edited["name"] == "Renamed"
            assert edited["is_temporary"] is True


def v12_manage_sites_in_the_selected_container(webdriver_binary):
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "config" / "Containers.json"

        def open_sites(index):
            return script("""
                const loaded = nextMessage("containerPermissions");
                rows()[arguments[0]].querySelector(".sites").click();
                return loaded;
            """, index)

        def add(host, never_ask=False):
            return script("""
                const added = nextMessage("containerSiteAdded");
                document.querySelector("#host").value = arguments[0];
                document.querySelector("#never-ask").checked = arguments[1];
                document.querySelector("#add-site button").click();
                return added;
            """, host, never_ask)

        with open_containers(webdriver_binary, directory) as script:
            first, second = [entry["id"] for entry in json.loads(path.read_text())["containers"][:2]]
            assert open_sites(0) == {"id": first, "permissions": []}
            for invalid in ("*.com", "a.*.example.com", "not a host", "https://example.com", "/path", "example.com/a?b", "example.com/*", "example.com:65536"):
                assert not add(invalid)
                assert script('return document.querySelector("#site-error").textContent.length > 0')
            assert json.loads(path.read_text())["assignments"] == []
            assert add("*.Example.com")
            wildcard = {"host_key": "*.example.com", "container": first, "never_ask": False}
            assert json.loads(path.read_text())["assignments"] == [wildcard]
            assert script('return document.querySelector("#assigned li").textContent.includes("*.example.com")')
            assert script("""
                const removed = nextMessage("containerSiteRemoved");
                document.querySelector("#assigned button").click();
                return removed;
            """)
            assert json.loads(path.read_text())["assignments"] == []

            assert add("github.com")
            assert add("GitHub.com/opendream/")
            whole = {"host_key": "github.com", "container": first, "never_ask": False}
            assert json.loads(path.read_text())["assignments"] == [whole, dict(whole, path="/opendream")]
            assert script("""
                return [...document.querySelectorAll("#assigned .identity")].map(site => site.firstChild.textContent);
            """) == ["github.com", "github.com/opendream"]
            for remaining in ([whole], []):
                assert script("""
                    const removed = nextMessage("containerSiteRemoved");
                    [...document.querySelectorAll("#assigned button")].at(-1).click();
                    return removed;
                """)
                assert json.loads(path.read_text())["assignments"] == remaining

            assert add("  BÜCHER.example:8443  ", True)
            assert add("[2001:0db8::1]")
            domain = {"host_key": "xn--bcher-kva.example:8443", "container": first, "never_ask": True}
            address = {"host_key": "[2001:db8::1]", "container": first, "never_ask": False}
            assert json.loads(path.read_text())["assignments"] == [domain, address]
            assert script('return document.querySelectorAll("#assigned li").length') == 2
            assert script('return document.querySelector("#assigned li").textContent.includes("Open without asking")')
            script('document.querySelector("#done").click()')
            assert open_sites(1) == {"id": second, "permissions": []}
            assert script('return document.querySelectorAll("#assigned li").length') == 0
            assert add("xn--bcher-kva.example:8443")
            moved = dict(domain, container=second, never_ask=False)
            assert json.loads(path.read_text())["assignments"] == [moved, address]
            assert not script("""
                const removed = nextMessage("containerSiteRemoved");
                ladybird.sendMessage("removeContainerSite", { id: arguments[0], host_key: arguments[1] });
                return removed;
            """, first, moved["host_key"])

        with open_containers(webdriver_binary, directory) as script:
            open_sites(1)
            assert script('return document.querySelectorAll("#assigned li").length') == 1
            assert script('return document.querySelector("#assigned li").textContent.includes("xn--bcher-kva.example:8443")')
            assert script("""
                const removed = nextMessage("containerSiteRemoved");
                document.querySelector("#assigned button").click();
                return removed;
            """)
            assert script('return document.querySelectorAll("#assigned li").length') == 0
            assert json.loads(path.read_text())["assignments"] == [address]
            unknown = "7c9e6679-7425-40de-944b-e07fc1f90ae7"
            assert script("""
                const loaded = nextMessage("containerPermissions");
                ladybird.sendMessage("loadContainerPermissions", { id: arguments[0] });
                return loaded;
            """, unknown) == {"id": unknown}


def v9_v15_confirm_container_actions_in_a_shared_profile(webdriver_binary):
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "config" / "Containers.json"
        with open_containers(webdriver_binary, directory) as script:
            original = json.loads(path.read_text())
            first = original["containers"][0]
            assert script("""
                const added = nextMessage("containerSiteAdded");
                ladybird.sendMessage("addContainerSite", { id: arguments[0], host_key: "example.org", never_ask: false });
                return added;
            """, first["id"])
            assigned = json.loads(path.read_text())

            def prepare(button):
                assert script("""
                    const prepared = nextMessage("containerActionPrepared");
                    rows()[0].querySelector(arguments[0]).click();
                    return prepared;
                """, button) == {"id": first["id"], "remove": button == ".delete", "tabCount": 0}
                assert script('return document.querySelector("#confirmation").open')
                assert first["name"] in script('return document.querySelector("#action-title").textContent')
                assert "0 open tabs" in script('return document.querySelector("#tab-count").textContent')

            def confirm():
                assert script("""
                    const finished = nextMessage("containerActionFinished");
                    document.querySelector("#confirm-action").click();
                    return finished;
                """) == "deferred"
                assert not script('return document.querySelector("#confirmation").open')
                assert "next time" in script('return document.querySelector("#result").textContent')

            for button in (".clear", ".delete"):
                prepare(button)
                script('document.querySelector("#cancel-action").click()')
                assert not script('return document.querySelector("#confirmation").open')
                assert script("""
                    const finished = nextMessage("containerActionFinished");
                    ladybird.sendMessage("confirmContainerAction", { id: arguments[0], remove: arguments[1] });
                    return finished;
                """, first["id"], button == ".delete") == "changed"
                assert json.loads(path.read_text()) == assigned

            # A registry update while the dialog is open must not leave a stale name to confirm.
            prepare(".delete")
            assert script("""
                const saved = nextMessage("containerSaved");
                ladybird.sendMessage("saveContainer", arguments[0]);
                return saved;
            """, dict(first, name="Renamed"))
            assert not script('return document.querySelector("#confirmation").open')
            assert script('return document.querySelector("#error").textContent.includes("changed")')
            first = dict(first, name="Renamed")
            assigned["containers"][0] = first

            prepare(".clear")
            confirm()
            # NB: A clear that is left for the next start has an entry from its beginning and one from when it was left.
            written = json.loads(path.read_text())
            assert set(written["pending_clear"]) == {first["id"]}
            assert dict(written, pending_clear=[]) == dict(assigned, pending_clear=[])
            assert script("return rows()[0].dataset.id") == first["id"]
            prepare(".delete")
            confirm()
            assert json.loads(path.read_text())["pending_delete"] == [first["id"]]
            assert script("return rows().map(row => row.dataset.id)") == [c["id"] for c in original["containers"][1:]]
            for stale in (first["id"], "invalid", "7c9e6679-7425-40de-944b-e07fc1f90ae7"):
                assert script("""
                    const prepared = nextMessage("containerActionPrepared");
                    ladybird.sendMessage("prepareContainerAction", { id: arguments[0], remove: false });
                    return prepared;
                """, stale) == {}


def v27_reopen_sites_before_close_event(webdriver_binary):
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "config" / "Containers.json"
        with open_containers(webdriver_binary, directory) as script:
            second = json.loads(path.read_text())["containers"][1]["id"]
            script("""
                const loaded = nextMessage("containerPermissions");
                rows()[0].querySelector(".sites").click();
                return loaded;
            """)
            # Open the next dialog in the same task, then let the first dialog's close event run.
            script("""
                const closed = new Promise(resolve => {
                    document.querySelector("#sites").addEventListener("close", () => resolve(true), { once: true });
                });
                document.querySelector("#done").click();
                rows()[1].querySelector(".sites").click();
                return closed;
            """)
            assert script("""
                const added = nextMessage("containerSiteAdded");
                document.querySelector("#host").value = "example.org";
                document.querySelector("#add-site button").click();
                return added;
            """)
            assert json.loads(path.read_text())["assignments"] == [
                {"host_key": "example.org", "container": second, "never_ask": False}
            ]


def v33_choose_a_container_for_each_new_tab(webdriver_binary):
    toggle = """
        const loaded = nextMessage("loadContainers");
        document.querySelector("#choose-for-new-tab").click();
        return loaded.then(data => data.chooseContainerForNewTab);
    """
    checked = 'return document.querySelector("#choose-for-new-tab").checked'
    # The setting lives in Settings.json, so a broken container list does not block it.
    for registry in (None, "broken"):
        with tempfile.TemporaryDirectory() as directory:
            config = Path(directory) / "config"
            config.mkdir()
            if registry is not None:
                (config / "Containers.json").write_text(registry)

            def saved():
                return json.loads((config / "Settings.json").read_text())["chooseContainerForNewTab"]

            with open_containers(webdriver_binary, directory) as script:
                assert script('return document.querySelector("#new-tab-setting").checkVisibility()')
                assert not script(checked)
                script('ladybird.sendMessage("setChooseContainerForNewTab", "yes")')
                assert script(toggle) is True
                assert script(checked)
                assert saved() is True
            with open_containers(webdriver_binary, directory) as script:
                assert script(checked)
                assert script(toggle) is False
                assert not script(checked)
                assert saved() is False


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
            for remove in (False, True):
                assert script("""
                    const prepared = nextMessage("containerActionPrepared");
                    ladybird.sendMessage("prepareContainerAction", { id: rows()[0].dataset.id, remove: arguments[0] });
                    return prepared;
                """, remove) == {}
            assert not script("""
                const added = nextMessage("containerSiteAdded");
                ladybird.sendMessage("addContainerSite", { id: rows()[0].dataset.id, host_key: "example.org", never_ask: false });
                return added;
            """)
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
    v31_editor_keeps_and_checks_the_proxy(binary)
    v34_page_shows_a_temporary_container_and_an_edit_keeps_it_so(binary)
    v27_reopen_sites_before_close_event(binary)
    v12_manage_sites_in_the_selected_container(binary)
    v9_v15_confirm_container_actions_in_a_shared_profile(binary)
    v14_read_only_registry_disables_edits(binary)
    v33_choose_a_container_for_each_new_tab(binary)
