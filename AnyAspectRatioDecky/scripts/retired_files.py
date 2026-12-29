"""What older versions of the mods installed that the current ones do not, from the repository's history.

update_catalog_hashes.py writes it into catalog.json as each mod's "retired_files", so the plugin can clean up
installs it has no record of. Nothing is listed by hand: a new version that drops a file adds it by itself.
"""

import hashlib
import io
import json
import subprocess
import zipfile
from pathlib import Path

REPOSITORY_ROOT = Path(__file__).resolve().parents[2]
CATALOG = "AnyAspectRatioDecky/catalog.json"
# Ninja Gaiden Sigma 2 once listed the Black Mod, a gameplay mod that players keep on purpose.
SKIPPED_APPS = {"0", "1580790"}

Retired = dict[str, dict[str, list[str]]]


class History:
    def __init__(self) -> None:
        self._git = subprocess.Popen(
            ["git", "cat-file", "--batch"], cwd=REPOSITORY_ROOT, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        )

    def __enter__(self) -> "History":
        return self

    def __exit__(self, *_: object) -> None:
        self._git.stdin.close()
        self._git.wait()
        self._git.stdout.close()

    def commits(self) -> list[str]:
        found = subprocess.run(["git", "log", "--format=%H", "--", CATALOG], cwd=REPOSITORY_ROOT, capture_output=True, check=True)
        return found.stdout.decode().split()

    def read(self, commit: str, path: str) -> bytes | None:
        self._git.stdin.write(f"{commit}:{path}\n".encode())
        self._git.stdin.flush()
        header = self._git.stdout.readline().split()
        if header[-1] == b"missing":
            return None
        content = self._git.stdout.read(int(header[2]) + 1)[:-1]
        return content if header[1] == b"blob" else None


def _contents(history: History, commit: str, source: dict, files: list[str]) -> dict[str, bytes]:
    """The dropped files as that commit's version of the mod installed them."""
    if source.get("kind") == "files":
        origin = {item["destination"]: item["path"] for item in source["files"]}
        found = {file: history.read(commit, origin[file]) for file in files if file in origin}
    elif source.get("kind") == "directory":
        found = {file: history.read(commit, f"{source['path']}/{file}") for file in files}
    elif archive := history.read(commit, source.get("path") or ""):
        prefix = f"{source['destination']}/" if source.get("destination") else ""
        with zipfile.ZipFile(io.BytesIO(archive)) as zipped:
            members = {name.replace("\\", "/"): name for name in zipped.namelist()}
            found = {file: zipped.read(members[member]) for file in files if (member := file.removeprefix(prefix)) in members}
    else:
        found = {}
    return {file: content for file, content in found.items() if content is not None}


def retired_files(catalog: dict) -> Retired:
    """Per mod id: each path that an older version for the same game installed, with every checksum it had."""
    current: dict[str, list[dict]] = {}
    for mod in catalog["mods"]:
        if not mod.get("manual") and mod["steam_app_id"] not in SKIPPED_APPS:
            current.setdefault(mod["steam_app_id"], []).append(mod)
    in_use = {app: {file.casefold() for mod in mods for file in mod["files"]} for app, mods in current.items()}
    # What the catalog already lists stays: squashing commits removes versions from the history.
    digests: dict[str, dict[str, set[str]]] = {}
    for app, mods in current.items():
        for mod in mods:
            for file, known in mod.get("retired_files", {}).items():
                if file.casefold() not in in_use[app]:
                    digests.setdefault(app, {}).setdefault(file, set()).update(known)

    seen = set()
    with History() as history:
        for commit in history.commits():
            for old in json.loads(history.read(commit, CATALOG) or b"{}").get("mods", []):
                app = old.get("steam_app_id")
                if app not in current or old.get("manual") or "source" not in old:  # The first catalogs had no source.
                    continue
                backed_up = {old["files"][0]} if old.get("backup_file") else {item["target"] for item in old.get("backups", [])}
                dropped = [file for file in old["files"] if file.casefold() not in in_use[app] and file not in backed_up]
                key = json.dumps([app, dropped, old["source"]])
                if not dropped or key in seen:
                    continue
                seen.add(key)
                for file, content in _contents(history, commit, old["source"], dropped).items():
                    digests.setdefault(app, {}).setdefault(file, set()).add(hashlib.sha256(content).hexdigest())
    return {
        mod["id"]: {file: sorted(known) for file, known in sorted(digests[app].items())}
        for app, mods in current.items() if app in digests for mod in mods
    }
