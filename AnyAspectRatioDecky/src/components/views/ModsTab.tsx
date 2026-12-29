import { Fragment, useEffect, useState, useSyncExternalStore } from "react";
import {
  ButtonItem,
  ConfirmModal,
  DialogButton,
  Focusable,
  Navigation,
  PanelSection,
  PanelSectionRow,
  showModal,
} from "@decky/ui";
import { openFilePicker } from "@decky/api";
import type { FileSelectionType } from "@decky/api";
import { getCredits, importOfflinePack, clearLocalData, updateDependencies, DEFAULT_PICKER_DIRECTORY } from "../../services/callables";
import { showErrorModal } from "../../services/modals";
import { GuideView, guides, type Guide } from "./GuideView";
import { ScrollText } from "./ScrollText";
import { useManualRefresh } from "../../services/manualRefresh";
import { CleanupModal } from "../modals/CleanupModal";
import { APPLIED_BLUE, errorText, formatBytes, formatCatalogUpdate, NOTE_STYLE, SUMMARY_STYLE } from "../../services/formatters";
import type { CreditsInfo } from "../../services/types";
import { t } from "../../i18n";

const SUPPORTERS = ["Adrenadylan", "SanjiSasuke", "Mike", "woasnoafloaf", "G3dE0nn"];

type ActionState = { busy: boolean; status: string; completions: number };

// Lives outside the component: the tab unmounts when switching tabs or closing the menu,
// but a running import must keep showing its progress when the tab is shown again.
let actionState: ActionState = { busy: false, status: "", completions: 0 };
const actionListeners = new Set<() => void>();

const updateActionState = (patch: Partial<ActionState>) => {
  actionState = { ...actionState, ...patch };
  actionListeners.forEach((listener) => listener());
};

const subscribeActionState = (listener: () => void) => {
  actionListeners.add(listener);
  return () => {
    actionListeners.delete(listener);
  };
};

const getActionState = () => actionState;

type Author = CreditsInfo["authors"][number];

const APPLIED_STYLE = { color: APPLIED_BLUE, fontWeight: "bold" } as const;

// "https://codeberg.org/Lyall" -> "Codeberg"
const siteName = (url: string) => {
  const site = new URL(url).hostname.replace(/^www\./, "").split(".")[0];
  return site.charAt(0).toUpperCase() + site.slice(1);
};

const AppliedCount = ({ applied, total, compact = false }: { applied: number; total: number; compact?: boolean }) => {
  const [before, after] = t("{applied} of {total} mods applied", { applied: "\u0000", total }).split("\u0000");
  // The author row is narrow: numbers only there, the full sentence stays for screen readers and in the author's dialog.
  if (compact) {
    return (
      <span aria-label={`${before}${applied}${after}`}>
        {applied ? <strong>{applied}</strong> : applied}/{total}
      </span>
    );
  }
  return (
    <span>
      {before}{applied ? <strong>{applied}</strong> : applied}{after}
    </span>
  );
};

const showAuthorMods = (author: Author, applied: number) =>
  showModal(
    <ConfirmModal strTitle={author.name} strOKButtonText={t("Close")} bAlertDialog>
      <div style={{ marginBottom: "8px" }}><AppliedCount applied={applied} total={author.mod_count} /></div>
      <div className="aar-scroll-pane" style={{ maxHeight: "60vh", overflowY: "auto" }}><ScrollText>
        {author.mods.map((mod, index) => (
          <div
            key={mod.id}
            style={{
              display: "flex", gap: "8px", padding: "4px 8px", borderRadius: "3px",
              background: index % 2 ? "transparent" : "rgba(255,255,255,0.05)",
              ...(mod.applied ? APPLIED_STYLE : { color: "#6b6b6b" }),
            }}
          >
            <span style={{ minWidth: "2.5em", textAlign: "right", flexShrink: 0 }}>{index + 1}.</span>
            <span>{mod.name}</span>
          </div>
        ))}
      </ScrollText></div>
    </ConfirmModal>,
  );

async function runAction<T extends { warning?: string | null; [key: string]: unknown }>(
  title: string,
  action: () => Promise<T>,
  doneMessage: string | ((result: T) => string),
  onDone: () => void,
  pendingMessage = t("Working..."),
) {
  if (actionState.busy) return;
  updateActionState({ busy: true, status: pendingMessage });
  try {
    const result = await action();
    const message = typeof doneMessage === "function" ? doneMessage(result) : doneMessage;
    updateActionState({ status: result.warning ? `${message} ${result.warning}` : message });
    onDone();
  } catch (reason) {
    updateActionState({ status: "" });
    showErrorModal(title, errorText(reason));
  } finally {
    updateActionState({ busy: false, completions: actionState.completions + 1 });
  }
}

const GUIDE_BUTTON_STYLE = { minWidth: 0, flex: 1, padding: "6px 8px" };

function GuidePage({ guide, onOpen, onBack }: { guide: Guide; onOpen: (guide: Guide) => void; onBack: () => void }) {
  const others = guides().filter((item) => item.id !== guide.id);
  return (
    <>
      <PanelSectionRow>
        <ButtonItem layout="below" onClick={onBack}>{t("Back")}</ButtonItem>
      </PanelSectionRow>
      <PanelSectionRow>
        <Focusable flow-children="row" style={{ display: "flex", gap: "8px", width: "100%" }}>
          {others.map((item) => (
            <DialogButton key={item.id} style={GUIDE_BUTTON_STYLE} onClick={() => onOpen(item)}>
              {item.title}
            </DialogButton>
          ))}
        </Focusable>
      </PanelSectionRow>
      <PanelSectionRow>
        <ScrollText><GuideView guide={guide} /></ScrollText>
      </PanelSectionRow>
    </>
  );
}

export function ModsTab({ onDataChanged }: { onDataChanged: () => void }) {
  const manualRefresh = useManualRefresh();
  const [guide, setGuide] = useState<Guide | null>(null);
  const [credits, setCredits] = useState<CreditsInfo | null>(null);
  const [error, setError] = useState("");
  const { busy, status, completions } = useSyncExternalStore(subscribeActionState, getActionState);

  useEffect(() => {
    let cancelled = false;
    getCredits().then(
      (value) => {
        if (!cancelled) {
          setCredits(value);
          setError("");
        }
      },
      (reason) => {
        if (!cancelled) setError(errorText(reason));
      },
    );
    return () => {
      cancelled = true;
    };
  }, [completions]);

  const importRepositoryZip = async () => {
    let picked;
    try {
      picked = await openFilePicker(
        0 as FileSelectionType,
        DEFAULT_PICKER_DIRECTORY,
        true,
        false,
        undefined,
        ["zip"],
      );
    } catch {
      return;
    }
    await runAction(
      t("Import failed"),
      () => importOfflinePack(picked.realpath || picked.path),
      t("Offline pack imported."),
      onDataChanged,
    );
  };

  const confirmDeleteLocalData = () =>
    showModal(
      <CleanupModal
        onConfirm={(choice) => runAction(
          t("Delete failed"),
          () => clearLocalData(choice.caches, choice.logs, choice.downloads),
          t("Selected local files deleted."),
          onDataChanged,
        )}
      />,
    );

  if (guide) {
    return (
      <PanelSection title={t("Mods")}>
        <GuidePage guide={guide} onOpen={setGuide} onBack={() => setGuide(null)} />
      </PanelSection>
    );
  }

  const pack = credits?.pack;
  return (
    <PanelSection title={t("Mods")}>
      <PanelSectionRow>
        <ButtonItem layout="below" onClick={() => setGuide(guides()[0])}>{t("How to use")}</ButtonItem>
      </PanelSectionRow>
      {manualRefresh && <PanelSectionRow>
        <ButtonItem
          layout="below"
          disabled={busy || !credits || credits.offline_mode}
          onClick={() => runAction(
            t("Update failed"),
            updateDependencies,
            formatCatalogUpdate,
            onDataChanged,
            t("Checking the repository for updates..."),
          )}
        >
          {t("Update catalog & mods")}
        </ButtonItem>
      </PanelSectionRow>}
      {error && <PanelSectionRow>{error}</PanelSectionRow>}
      {credits && (
        <PanelSectionRow>
          <div style={{ ...SUMMARY_STYLE, paddingTop: "8px" }}>
            <div>{t("{mods} mod(s) by {authors} author(s)", { mods: credits.mod_count, authors: credits.authors.length })}</div>
            {pack?.file_count
              ? t("local files: {count}, {size}", { count: pack.file_count, size: formatBytes(pack.size_bytes) })
              : t("no offline pack imported")}
          </div>
        </PanelSectionRow>
      )}
      {status && (
        <PanelSectionRow>
          <div role="status" style={{ fontSize: "12px", whiteSpace: "pre-wrap", overflowWrap: "anywhere" }}>{status}</div>
        </PanelSectionRow>
      )}
      {credits && (
        <PanelSectionRow>
          <div style={{ ...NOTE_STYLE, paddingTop: "8px" }}>
            {t("Thank you to every author below. Your free, public fixes let us enjoy our games on the screens we love.")}
          </div>
        </PanelSectionRow>
      )}
      {credits?.authors.map((author, index, authors) => {
        const links = [
          ...(author.url ? [{ label: siteName(author.url), url: author.url }] : []),
          ...author.support,
        ];
        const applied = author.mods.filter((mod) => mod.applied).length;
        return (
          <Fragment key={`${author.name}|${author.url}`}>
          {author.external && !authors[index - 1]?.external && (
            <PanelSectionRow>
              <div style={{ paddingTop: "16px" }}>
                <div style={{ fontWeight: "bold" }}>{t("External Source (untested)")}</div>
                <div style={NOTE_STYLE}>
                  {t("These mods may not be redistributed, but they are free for anyone to download and use. Please visit the original page for more details.")}
                </div>
              </div>
            </PanelSectionRow>
          )}
          <PanelSectionRow>
            <div style={{ width: "100%", paddingTop: "16px" }}>
              <DialogButton
                style={{
                  display: "flex", alignItems: "center", justifyContent: "space-between", flexWrap: "wrap", gap: "2px 8px",
                  width: "100%", minWidth: 0, minHeight: "40px", padding: "8px 10px", whiteSpace: "normal", textAlign: "left",
                }}
                onClick={() => showAuthorMods(author, applied)}
              >
                <span style={{ fontSize: "15px", fontWeight: 600, overflowWrap: "anywhere" }}>{author.name}</span>
                <span style={SUMMARY_STYLE}><AppliedCount applied={applied} total={author.mod_count} compact /></span>
              </DialogButton>
              <Focusable flow-children="grid" style={{ display: "flex", gap: "8px", marginTop: "6px", flexWrap: "wrap" }}>
                {links.map((link) => (
                  <DialogButton
                    key={link.url}
                    style={{
                      flex: "1 1 30%", minWidth: 0, minHeight: "34px", padding: "4px", fontSize: "14px",
                      whiteSpace: "normal", overflowWrap: "anywhere",
                    }}
                    disabled={credits.offline_mode}
                    onClick={() => Navigation.NavigateToExternalWeb(link.url)}
                  >
                    {link.label}
                  </DialogButton>
                ))}
              </Focusable>
              {author.name === "TLin-Y" && (
                <div style={{ ...NOTE_STYLE, marginTop: "8px" }}>
                  {t("Special thanks to supporters")}
                  <div>{SUPPORTERS.join(" · ")}</div>
                </div>
              )}
            </div>
          </PanelSectionRow>
          </Fragment>
        );
      })}
      {/* These actions belong after the authors. Don't briefly put them at the top while credits load. */}
      {(credits || error) && (
        <>
          <PanelSectionRow>
            <ButtonItem layout="below" disabled={busy} onClick={importRepositoryZip}>
              {t("Import offline mods pack")}
            </ButtonItem>
          </PanelSectionRow>
          <PanelSectionRow>
            <ButtonItem layout="below" disabled={busy} onClick={confirmDeleteLocalData}>
              {t("Delete all local files and caches")}
            </ButtonItem>
          </PanelSectionRow>
        </>
      )}
    </PanelSection>
  );
}
