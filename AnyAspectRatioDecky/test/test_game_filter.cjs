const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");
const test = require("node:test");
const ts = require("typescript");

function loadFilter() {
  const file = path.join(__dirname, "..", "src", "services", "gameFilter.ts");
  const module = { exports: {} };
  const code = ts.transpileModule(fs.readFileSync(file, "utf8"), {
    compilerOptions: { module: ts.ModuleKind.CommonJS, target: ts.ScriptTarget.ES2020 },
  }).outputText;
  vm.runInNewContext(code, { module, exports: module.exports });
  return module.exports.gameMatchesFilter;
}

const matches = loadFilter();
const game = { app_name: "NINJA GAIDEN Σ2", mod_name: "Ninja Gaiden Sigma 2 Fix" };

test("An empty or blank filter shows every game", () => {
  assert.equal(matches(game, ""), true);
  assert.equal(matches(game, "   "), true);
});

test("Every word must appear in the game or fix name, ignoring case", () => {
  assert.equal(matches(game, "ninja"), true);
  assert.equal(matches(game, "  SIGMA   2 "), true);
  assert.equal(matches(game, "gaiden fix"), true);
  assert.equal(matches(game, "ninja 3"), false);
  assert.equal(matches(game, "persona"), false);
});

test("Short names, accents and signs do not get in the way", () => {
  for (const [name, queries] of [
    ["METAL GEAR SOLID 4: Guns of the Patriots", ["mgs", "mgs4", "MGS4 patriots"]],
    ["KINGDOM HEARTS III + Re Mind (DLC)", ["kh", "khiii"]],
    ["FINAL FANTASY VII REBIRTH", ["ff", "ffvii", "ff rebirth"]],
    ["Ori and the Will of the Wisps\u2122", ["wisps"]],
    ["Pok\u00e9mon", ["pokemon", "Pok\u00e9"]],
    ["\u30d5\u30a1\u30a4\u30ca\u30eb", ["\u30ca\u30eb"]],
  ]) for (const query of queries) assert.equal(matches({ app_name: name, mod_name: "" }, query), true, `${query} -> ${name}`);
  assert.equal(matches({ app_name: "METAL GEAR SOLID 4", mod_name: "" }, "mgs3"), false);
  assert.equal(matches({ app_name: "Hades", mod_name: undefined }, "h z"), false);
});

const { gameTitle, shownTitle } = (() => {
  const module = { exports: {} };
  const source = fs.readFileSync(path.join(__dirname, "../src/services/gameTitle.ts"), "utf8");
  const compiled = ts.transpileModule(source, { compilerOptions: { module: ts.ModuleKind.CommonJS, target: ts.ScriptTarget.ES2022 } }).outputText;
  new Function("module", "exports", compiled)(module, module.exports);
  return module.exports;
})();

test("names in capitals are shown in title case; abbreviations, numerals and mixed spellings stay", () => {
  for (const [steam, shown] of [
    ["KINGDOM HEARTS III + Re Mind (DLC)", "Kingdom Hearts III + Re Mind (DLC)"],
    ["METAL GEAR SOLID V: THE PHANTOM PAIN", "Metal Gear Solid V: The Phantom Pain"], ["THE KING OF FIGHTERS XV", "The King of Fighters XV"],
    ["AI: THE SOMNIUM FILES - nirvanA Initiative", "AI: The Somnium Files - nirvanA Initiative"], ["DEATH STRANDING DIRECTOR'S CUT", "Death Stranding Director's Cut"],
    ["KINGDOM HEARTS -HD 1.5+2.5 ReMIX-", "Kingdom Hearts -HD 1.5+2.5 ReMIX-"], ["DRAGON QUEST III HD-2D Remake", "Dragon Quest III HD-2D Remake"],
    ["NieR:Automata™", "NieR:Automata™"], ["Final Fantasy XIII", "Final Fantasy XIII"], ["モンスターハンター", "モンスターハンター"], ["", ""],
  ]) assert.equal(gameTitle(steam), shown);
  assert.equal(shownTitle("STAR OCEAN™ THE SECOND STORY R", "Star Ocean The Second Story R - Custom Aspect Ratio"), "Star Ocean The Second Story R");
  assert.equal(shownTitle("CASTLEVANIA Demo", "Castlevania - Fix"), "Castlevania Demo", "another name than the catalog's is kept");
});

test("the catalog and the README table write every game in title case, by the same name", () => {
  const catalog = JSON.parse(fs.readFileSync(path.join(__dirname, "../catalog.json"), "utf8"));
  const names = [...catalog.mods, ...catalog.author_downloads].map((mod) => mod.name);
  const rows = fs.readFileSync(path.join(__dirname, "../../README.md"), "utf8").split(/\r?\n/)
    .filter((line) => /^\|.*\]\(https:\/\/store\.steampowered\.com\/app\/\d/.test(line)).map((line) => line.split("|")[1].trim());
  assert.ok(rows.length > 200);
  // The catalog may write "The" where the rule cannot know that a subtitle starts.
  for (const name of [...names, ...rows]) assert.equal(gameTitle(name), name);
  const games = new Set(names.map((name) => name.replace(/ - (?!.* - ).*$/, "")));
  assert.deepEqual(rows.map((row) => row.replace(/ \(Offline\)$/, "")).filter((row) => !games.has(row)), []);
});
