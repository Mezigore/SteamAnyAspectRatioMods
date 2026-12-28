import { ButtonItem, DialogButton, Focusable, Navigation, PanelSection, PanelSectionRow, ToggleField } from "@decky/ui";
import { Fragment } from "react";
import { HIGHLIGHT_YELLOW, NOTE_STYLE } from "../../services/formatters";
import { openAuthorPage } from "../../services/modals";
import { DESKTOP_ACTIONS } from "../../services/platform";
import { applyBlocked, gameName, needsWindowsBuild, type SupportedGame } from "../../services/types";
import { gameDescription, GameTitle } from "./GameDetails";
import { t } from "../../i18n";

// Desktop lays nested sections out as a grid. On Steam each section adds another 16px inset.
const CardSection = DESKTOP_ACTIONS ? PanelSection : Fragment;
// minWidth 0: Steam's DialogButton has a 160px minimum, so two of them overflow the 300px Quick Access panel.
const ACTION_BUTTON_STYLE = { flex: "1 1 0", minWidth: 0, minHeight: "36px", padding: "4px", overflowWrap: "anywhere" } as const;
const fileName = (path: string) => path.split(/[\\/]/).pop() ?? path;

type Props = {
  first: SupportedGame;
  game: SupportedGame | undefined;
  groupId: string | null | undefined;
  toggleRevision: number;
  updating: boolean;
  /** The step this game's mod change is on, while it runs. */
  progress: string | null;
  readmeLoading: boolean;
  /** Another card has the same game (a second install): show where this one is. */
  showFolder: boolean;
  onSelect: () => void;
  onApply: (game: SupportedGame, applied: boolean) => void;
  onClear: (game: SupportedGame) => void;
  onEdit: (game: SupportedGame) => void;
  onReadme: (game: SupportedGame) => void;
  onLog: (game: SupportedGame) => void;
  onChooseDownload: (game: SupportedGame) => void;
};

export function GameCard({
  first, game, groupId, toggleRevision, updating, progress, readmeLoading, showFolder,
  onSelect, onApply, onClear, onEdit, onReadme, onLog, onChooseDownload,
}: Props) {
  const name = gameName(game ?? first);
  const label = (
    <span style={{ overflowWrap: "anywhere" }}>
      {game?.file_status === "partial" ? `${name} · ${t("Apply")} *` : name}
    </span>
  );
  if (!game) {
    return (
      <CardSection>
        <PanelSectionRow>
          <ToggleField
            key={`${groupId}-${toggleRevision}`}
            label={label}
            description={gameDescription(first, true)}
            checked={false}
            disabled={updating}
            onChange={(checked) => { if (checked) onSelect(); }}
          />
        </PanelSectionRow>
      </CardSection>
    );
  }

  const authorPage = game.download_page;
  const needsZip = !!authorPage && !game.download_file && game.file_status !== "complete";

  return (
    <CardSection>
      <PanelSectionRow>
        {game.manual ? <GameTitle game={game} /> : (
          <ToggleField
            key={`${game.steam_app_id}-${toggleRevision}`}
            label={label}
            description={gameDescription(game)}
            bottomSeparator="none"
            checked={game.file_status === "complete"}
            disabled={updating || !game.game_path || needsZip || (applyBlocked(game) && game.file_status !== "complete")}
            onChange={(checked) => onApply(game, checked)}
          />
        )}
      </PanelSectionRow>
      {showFolder && game.game_path && (
        <PanelSectionRow>
          <div style={{ opacity: 0.7, fontSize: "0.85em", overflowWrap: "anywhere" }}>{game.game_path}</div>
        </PanelSectionRow>
      )}
      {game.resolution_mismatch?.emulator && (
        <PanelSectionRow>
          <div role="alert" style={{ color: "#ff4d4d", fontWeight: "bold", overflowWrap: "anywhere" }}>
            {t("{emulator} runs this game at {resolution}, not this screen's shape. Open the game's settings in {emulator} and pick a resolution under “This screen's shape”.", {
              emulator: game.resolution_mismatch.emulator,
              resolution: game.resolution_mismatch.resolution ?? "",
            })}
          </div>
        </PanelSectionRow>
      )}
      {game.needs_first_start && (
        <PanelSectionRow>
          <div role="alert" style={{ color: HIGHLIGHT_YELLOW, overflowWrap: "anywhere" }}>
            {t("Start this game once in Steam, then open the Games tab again.")}
          </div>
        </PanelSectionRow>
      )}
      {game.native_build && !game.launch_wrapper && (
        <PanelSectionRow>
          <div role="alert" style={{ color: HIGHLIGHT_YELLOW, overflowWrap: "anywhere" }}>
            {needsWindowsBuild(game)
              ? t("Native {system} build detected — this fix requires the Windows build via Proton/Wine. After choosing Proton in the game's Steam Properties > Compatibility, open the Games tab again.", { system: game.native_build === "macos" ? "macOS" : "Linux" })
              : t("Could not tell which build of this game runs. This fix only works with the Windows build via Proton/Wine. After choosing Proton in the game's Steam Properties > Compatibility, open the Games tab again.")}
          </div>
        </PanelSectionRow>
      )}
      {groupId && <PanelSectionRow><div role="status">{t("Selected fix: {mod}", { mod: game.mod_name })}</div></PanelSectionRow>}
      {groupId && (game.manual || game.file_status === "not_detected") && (
        <PanelSectionRow>
          <ButtonItem layout="below" disabled={updating} onClick={() => onClear(game)}>
            {t("Clear game choice")}
          </ButtonItem>
        </PanelSectionRow>
      )}
      <PanelSectionRow>
        <Focusable flow-children="horizontal" style={{ display: "flex", gap: "8px", width: "100%", padding: game.manual ? "8px 0 4px" : "4px 0 12px" }}>
          {DESKTOP_ACTIONS && (
            <DialogButton
              style={ACTION_BUTTON_STYLE}
              onClick={() => DESKTOP_ACTIONS?.openFolder(game)}
              disabled={!game.game_path}
            >
              {t("Open")}
            </DialogButton>
          )}
          {needsZip ? (
            <>
              <DialogButton style={ACTION_BUTTON_STYLE} onClick={() => openAuthorPage(authorPage)}>
                {t("Get")}
              </DialogButton>
              <DialogButton
                style={ACTION_BUTTON_STYLE}
                disabled={updating}
                onClick={() => onChooseDownload(game)}
              >
                {t("Choose zip")}
              </DialogButton>
            </>
          ) : (
            <>
              {!game.manual && (
                <DialogButton
                  style={ACTION_BUTTON_STYLE}
                  onClick={() => onEdit(game)}
                  disabled={updating || !game.game_path}
                >
                  {t("Edit")}
                </DialogButton>
              )}
              <DialogButton
                style={ACTION_BUTTON_STYLE}
                onClick={() => authorPage ? Navigation.NavigateToExternalWeb(authorPage) : onReadme(game)}
                disabled={readmeLoading}
              >
                {t("ReadMe")}
              </DialogButton>
            </>
          )}
          {DESKTOP_ACTIONS?.showArgs && (game.launch_wrapper || game.wine_dll_overrides.length > 0) && (
            <DialogButton
              style={ACTION_BUTTON_STYLE}
              onClick={() => DESKTOP_ACTIONS?.showArgs?.(game)}
              disabled={!game.game_path}
            >
              {t("Args")}
            </DialogButton>
          )}
          {!!game.log_files?.length && (
            <DialogButton style={ACTION_BUTTON_STYLE} disabled={updating} onClick={() => onLog(game)}>
              {t("Log")}
            </DialogButton>
          )}
        </Focusable>
      </PanelSectionRow>
      {game.manual ? (
        <PanelSectionRow>
          <div style={NOTE_STYLE}>{t("Manual install — see the ReadMe")}</div>
        </PanelSectionRow>
      ) : (
        <>
          {(needsZip || game.download_file) && (
            <PanelSectionRow>
              <div role="status" style={{ overflowWrap: "anywhere" }}>
                {needsZip
                  ? t("Not hosted here. Get the zip from the author's page, then Scan.")
                  : t("Zip: {file}", { file: fileName(game.download_file ?? "") })}
              </div>
            </PanelSectionRow>
          )}
          {game.file_status === "partial" && (
            <PanelSectionRow>
              <ButtonItem layout="below" disabled={updating || !game.game_path} onClick={() => onApply(game, false)}>
                {t("Remove partial mod files")}
              </ButtonItem>
            </PanelSectionRow>
          )}
          {(progress || game.file_status === "partial") && (
            <PanelSectionRow>
              <div role="status" style={progress ? { color: HIGHLIGHT_YELLOW } : undefined}>
                {progress
                  ? `${progress}...`
                  : t("* Incomplete — {present}/{total} mod files present", {
                    present: game.files_present.length,
                    total: game.files_present.length + game.files_missing.length,
                  })}
              </div>
            </PanelSectionRow>
          )}
        </>
      )}
    </CardSection>
  );
}
