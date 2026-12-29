import asyncio
import threading
from dataclasses import replace
from unittest.mock import patch

from support.builders import catalog_mod
from support.plugin import PluginTest

CELESTE = catalog_mod("celeste")
WAIT_SECONDS = 5


class ResponsivenessTests(PluginTest):
    """The panel must keep getting answers while a slow operation runs."""

    def setUp(self) -> None:
        super().setUp()
        self.started = threading.Event()
        self.release = threading.Event()
        self.addCleanup(self.release.set)
        self.running = self.most_running = 0
        for name, result in (
            ("apply_mod_files", []), ("update_dependencies", {"mod_count": 1, "catalog_changed": False}),
            ("fetch_mod_readme", ""), ("read_mod_ini", ("", True)), ("write_mod_ini", True), ("read_mod_log", ("", False)),
        ):
            self.patch(self.main, name, lambda *_, result=result, **__: self.slow(result))
        self.patch(self.main.Plugin, "_resolve_mod_game", lambda *_, **__: (CELESTE, str(self.game)))

    def patch(self, target: object, name: str, replacement: object) -> None:
        patcher = patch.object(target, name, replacement)
        patcher.start()
        self.addCleanup(patcher.stop)

    def slow(self, result: object) -> object:
        self.running += 1
        self.most_running = max(self.most_running, self.running)
        self.started.set()
        self.release.wait(WAIT_SECONDS)
        self.running -= 1
        return result

    async def answers_while_running(self, method: str, *args: object) -> bool:
        job = asyncio.create_task(getattr(self.plugin, method)(*args))
        self.assertTrue(await asyncio.to_thread(self.started.wait, WAIT_SECONDS), method)
        await self.plugin.get_cached_scan()
        answered_first = not job.done() and not self.release.is_set()
        self.release.set()
        await job
        return answered_first

    def test_the_saved_list_is_answered_during_every_slow_operation(self) -> None:
        game = (CELESTE.mod_id, str(self.game))
        self.patch(self.main.Plugin, "_get_mod_definition", lambda *_: CELESTE)
        for method, args in (
            ("set_mod_applied", (*game, True)), ("update_dependencies", ()), ("get_mod_readme", (CELESTE.mod_id,)),
            ("get_mod_ini", game), ("get_mod_log", (*game, "Fix.log")), ("save_mod_ini", (*game, "x")),
        ):
            with self.subTest(method):
                self.started.clear()
                self.release.clear()
                self.assertTrue(asyncio.run(asyncio.wait_for(self.answers_while_running(method, *args), WAIT_SECONDS)))

    def test_changes_run_one_at_a_time(self) -> None:
        async def apply_three_times() -> None:
            jobs = [asyncio.create_task(self.plugin.set_mod_applied(CELESTE.mod_id, str(self.game), True)) for _ in range(3)]
            await asyncio.to_thread(self.started.wait, WAIT_SECONDS)
            await asyncio.sleep(0.05)
            self.release.set()
            await asyncio.gather(*jobs)

        asyncio.run(apply_three_times())
        self.assertEqual(self.most_running, 1)

    def test_a_failed_change_does_not_block_the_next_one(self) -> None:
        self.release.set()
        self.patch(self.main, "apply_mod_files", lambda *_, **__: (_ for _ in ()).throw(OSError("disk full")))
        with self.assertRaises(OSError):
            self.call("set_mod_applied", CELESTE.mod_id, str(self.game), True)
        self.assertEqual(self.call("save_mod_ini", CELESTE.mod_id, str(self.game), "x")["saved"], True)

    def test_a_scan_overtaken_by_a_change_is_not_saved(self) -> None:
        report = self.report(CELESTE)

        def scan_while_a_mod_is_applied(*_args: object, **_kwargs: object):
            self.release.set()
            asyncio.run(self.plugin.set_mod_applied(CELESTE.mod_id, str(self.game), True))
            return report

        self.patch(self.main.Plugin, "_scan", scan_while_a_mod_is_applied)
        self.call("scan_supported_games")
        self.assertIsNone(self.store.load_last_scan())
        self.patch(self.main.Plugin, "_scan", lambda *_, **__: report)
        self.call("scan_supported_games")
        self.assertIsNotNone(self.store.load_last_scan())

    def test_settings_changed_at_the_same_time_are_all_kept(self) -> None:
        folders = [f"/games/{index}" for index in range(20)]
        threads = [
            threading.Thread(target=self.store.update_settings, args=(
                lambda current, folder=folder: replace(current, custom_game_dirs=(*current.custom_game_dirs, folder)),
            )) for folder in folders
        ]
        for thread in threads:
            thread.start()
        for thread in threads:
            thread.join()
        self.assertEqual(sorted(self.store.load_settings().custom_game_dirs), sorted(folders))
