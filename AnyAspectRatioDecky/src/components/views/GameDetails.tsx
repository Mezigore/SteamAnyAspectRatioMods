import { ButtonItem, DialogButton, PanelSectionRow } from "@decky/ui";
import { useState } from "react";
import ReactMarkdown from "react-markdown";
import { APPLIED_BLUE, NOTE_STYLE } from "../../services/formatters";
import { isEditableIniLine } from "../../services/modals";
import { gameName, isFolderGame, type ModLogResult, type SupportedGame } from "../../services/types";
import { EditableValue } from "./EditableValue";
import { ScrollText } from "./ScrollText";
import { t } from "../../i18n";

const GUIDE_STYLE = { color: "#8b929a", fontSize: "0.85em", overflowWrap: "anywhere", whiteSpace: "pre-wrap" } as const;

function IniText({ line }: { line: string }) {
  const text = line.trim();
  if (!text) return <div style={{ height: "0.5em" }} />;
  if (text.startsWith("[")) return <strong style={{ color: APPLIED_BLUE, marginTop: "0.5em", overflowWrap: "anywhere" }}>{text}</strong>;
  return <div style={{ ...GUIDE_STYLE, fontStyle: "italic" }}>{text.replace(/^[;#]\s?/, "")}</div>;
}

// Tags hold only letters, digits, - and _, so "4x3-to-16x9" stands for "4:3 -> 16:9".
function tagLabel(tag: string): string {
  return tag
    .replace(/[-_]/g, " ")
    .replace(/(\d+)x(\d+) to (\d+)x(\d+)/g, "$1:$2 -> $3:$4")
    .replace(/\b(fov|wip|f9)\b/g, (word) => word.toUpperCase())
    .replace(/\breadme\b/g, "ReadMe")
    .replace(/ (report to )(\w)/, (_, prefix, initial) => ` — ${prefix}${initial.toUpperCase()}`)
    .replace(/^\w/, (letter) => letter.toUpperCase());
}

export function gameDescription(game: SupportedGame, unresolved = false) {
  const tags = [
    ...(game.display_tags ?? []).map(tagLabel),
    game.manual && t("Manual install"),
    game.offline_only && t("Offline"),
    game.source_kind === "local_archive" && t("Custom"),
    isFolderGame(game) ? t("Folder") : (unresolved || game.matched_by_executable) && ".exe",
    game.runtime,
  ].filter(Boolean).join(" · ");
  if (!tags && !game.update_available) return undefined;
  return (
    <span style={{ overflowWrap: "anywhere" }}>
      {game.update_available && <strong>{t("New")}</strong>}
      {game.update_available && tags && " · "}{tags}
    </span>
  );
}

export function GameTitle({ game }: { game: SupportedGame }) {
  const description = gameDescription(game);
  return (
    <div style={{ paddingTop: "12px", overflowWrap: "anywhere" }}>
      <strong style={{ fontWeight: 600, color: "#dcdedf" }}>{gameName(game)}</strong>
      {description && <div style={NOTE_STYLE}>{description}</div>}
    </div>
  );
}

// img.shields.io/badge/<label>-<message>-<color>: "--" is a dash, "__" an underscore, "_" a space.
const SHIELDS_BADGE = /^https:\/\/img\.shields\.io\/badge\/([^?]+)/;

// The desktop app loads remote images only from raw.githubusercontent.com, so shields.io badges are drawn from their URL text.
function ReadmeImage({ src, alt }: { src?: string; alt?: string }) {
  const parts = SHIELDS_BADGE.exec(src ?? "")?.[1].split(/(?<!-)-(?!-)/).map((part) =>
    decodeURIComponent(part.replace(/--/g, "-").replace(/__?/g, (s) => (s.length === 2 ? "_" : " "))));
  if (parts?.length !== 3) return <img src={src} alt={alt} style={{ maxWidth: "100%", height: "auto" }} />;
  const [label, message, color] = parts;
  const cell = { padding: "4px 8px" };
  return (
    <span title={alt} style={{
      display: "inline-flex", borderRadius: 3, overflow: "hidden", verticalAlign: "middle", margin: "2px 0",
      color: "#fff", fontSize: "0.75em", fontWeight: 700, letterSpacing: "0.05em", textTransform: "uppercase",
    }}>
      <span style={{ ...cell, background: "#555" }}>{label}</span>
      <span style={{ ...cell, background: /^[0-9a-f]{3,8}$/i.test(color) ? `#${color}` : color }}>{message}</span>
    </span>
  );
}

export const LogText = ({ text }: { text: string }) => (
  <pre style={{ whiteSpace: "pre-wrap", overflowWrap: "anywhere" }}>{text}</pre>
);

type Props = {
  game: SupportedGame;
  view: "manage" | "readme" | "log";
  readme: { title: string; content: string; loading: boolean };
  logs: ModLogResult[] | null;
  ini: { lines: string[]; loaded: boolean; exists: boolean; saving: boolean; status: string };
  onBack: () => void;
  onIniCommit: (index: number, value: string) => void;
};

export function GameDetails({ game, view, readme, logs, ini, onBack, onIniCommit }: Props) {
  const [showFiles, setShowFiles] = useState(false);
  return (
    <>
      <PanelSectionRow>
        <ButtonItem layout="below" onClick={onBack}>{t("Back to games")}</ButtonItem>
      </PanelSectionRow>
      <PanelSectionRow><GameTitle game={game} /></PanelSectionRow>
      {view === "readme" ? (
        <PanelSectionRow>
          <ScrollText><div className="aar-scroll-pane aar-readme" style={{ overflowWrap: "anywhere" }}>
            {readme.loading ? t("Loading ReadMe...") : (
              <>
                <div style={{ opacity: 0.7, fontSize: "0.85em" }}>
                  {t("Game folder: {path}", { path: game.game_path ?? t("unknown") })}
                </div>
                <strong>{readme.title}</strong>
                <ReactMarkdown components={{ img: ({ src, alt }) => <ReadmeImage src={typeof src === "string" ? src : undefined} alt={alt} /> }}>
                  {readme.content}
                </ReactMarkdown>
              </>
            )}
          </div></ScrollText>
        </PanelSectionRow>
      ) : view === "log" ? (
        <PanelSectionRow>
          <ScrollText><div className="aar-scroll-pane" style={{ overflowWrap: "anywhere", width: "100%" }}>
            {logs ? logs.map((entry) => (
              <div key={entry.name}>
                <strong>{entry.name}</strong>
                {"error" in entry ? (
                  <div role="status">{t("Could not load log: {error}", { error: entry.error })}</div>
                ) : (
                  <>
                    {entry.truncated && <div>{t("Showing the last 256 KiB of this log.")}</div>}
                    <LogText text={entry.content} />
                  </>
                )}
              </div>
            )) : t("Loading mod log...")}
          </div></ScrollText>
        </PanelSectionRow>
      ) : (
        <>
          {game.mod_files.length > 0 && (
            <PanelSectionRow>
              <DialogButton
                style={{ width: "100%", minWidth: 0, padding: "8px", margin: "8px 0" }}
                onClick={() => setShowFiles((shown) => !shown)}
              >
                {t("Mod files ({count})", { count: game.mod_files.length })}
              </DialogButton>
            </PanelSectionRow>
          )}
          {showFiles && game.mod_files.map((file) => (
            <PanelSectionRow key={file}><div style={GUIDE_STYLE}>{file}</div></PanelSectionRow>
          ))}
          {game.ini_file ? (
            <>
              <PanelSectionRow><strong>{t("Configuration: {file}", { file: game.ini_file })}</strong></PanelSectionRow>
              {(!ini.loaded || !ini.exists || ini.saving) && (
                <PanelSectionRow>
                  <div style={GUIDE_STYLE}>
                    {!ini.loaded ? t("Loading INI configuration...") : !ini.exists ? t("INI file is not installed yet.") : t("Saving configuration...")}
                  </div>
                </PanelSectionRow>
              )}
              {ini.lines.map((line, index) => (
                <PanelSectionRow key={`${game.mod_id}-ini-line-${index}`}>
                  {isEditableIniLine(line) ? (
                    <EditableValue
                      value={line}
                      disabled={!ini.loaded}
                      onCommit={(value) => onIniCommit(index, value)}
                    />
                  ) : (
                    <IniText line={line} />
                  )}
                </PanelSectionRow>
              ))}
              {ini.status && <PanelSectionRow><div role="status">{ini.status}</div></PanelSectionRow>}
            </>
          ) : (
            <PanelSectionRow><div>{t("This mod does not define an INI configuration file.")}</div></PanelSectionRow>
          )}
        </>
      )}
    </>
  );
}
