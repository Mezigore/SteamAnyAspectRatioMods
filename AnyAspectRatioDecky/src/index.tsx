import {
  staticClasses,
  DialogButton,
  Focusable,
  PanelSection,
  PanelSectionRow,
} from "@decky/ui";
import { definePlugin } from "@decky/api";
import { useState, useEffect, useRef } from "react";

import { PLUGIN_NAME, PLUGIN_VERSION, getLanguagePreference, getOfflineMode, refreshCatalog } from "./services/callables";
import { HIGHLIGHT_YELLOW } from "./services/formatters";
import { onLanguageChange, setLanguage, t } from "./i18n";
import { useRemembered } from "./services/remembered";
import { manualRefreshShown } from "./services/manualRefresh";
import { modFilesChanging } from "./services/modToggle";
import GamesTab from "./components/views/GamesTab";
import { SettingsTab } from "./components/views/SettingsTab";
import { ModsTab } from "./components/views/ModsTab";

type TabId = "games" | "mods" | "settings";

// Opening the panel or the Games tab fetches the newest catalog and rescans, at most this often.
const AUTO_CHECK_INTERVAL_MS = 10_000;
let lastAutoCheck = -AUTO_CHECK_INTERVAL_MS;

function Content() {
  const [tab, setTab] = useRemembered<TabId>("tab", "games");
  const [dataRevision, setDataRevision] = useState(0);
  const [hiddenRevision, setHiddenRevision] = useState(0);
  const [scanRequest, setScanRequest] = useState(0);
  // A catalog or settings change refreshes the game list the same way opening the panel does.
  const onDataChanged = () => {
    setDataRevision((revision) => revision + 1);
    if (!manualRefreshShown()) setScanRequest((request) => request + 1);
  };
  const [offlineMode, setOfflineMode] = useState(false);
  const [checkingCatalog, setCheckingCatalog] = useState(false);
  const [checkRequest, setCheckRequest] = useState(0);
  const open = useRef(true);
  useEffect(() => () => {
    open.current = false;
  }, []);
  const [, setLanguageRevision] = useState(0);

  useEffect(() => {
    const unsubscribe = onLanguageChange(() => setLanguageRevision((revision) => revision + 1));
    getLanguagePreference()
      .then(setLanguage)
      .catch((error) => console.error("Could not read the language setting:", error));
    return unsubscribe;
  }, []);

  useEffect(() => {
    // With the manual buttons shown, the user decides when to fetch and scan.
    if (manualRefreshShown() || modFilesChanging() || Date.now() - lastAutoCheck < AUTO_CHECK_INTERVAL_MS) return;
    lastAutoCheck = Date.now();
    void (async () => {
      try {
        if (!await getOfflineMode()) {
          setCheckingCatalog(true);
          await refreshCatalog();
        }
      } catch (error) {
        console.error("Could not check for mod updates:", error);
      }
      if (!open.current) return;
      setCheckingCatalog(false);
      setScanRequest((request) => request + 1);
    })();
  }, [checkRequest]);

  useEffect(() => {
    getOfflineMode()
      .then(setOfflineMode)
      .catch((error) => console.error("Could not read offline mode:", error));
  }, [dataRevision]);

  const tabs: Array<{ id: TabId; label: string }> = [
    { id: "games", label: t("Games") },
    { id: "mods", label: t("Mods") },
    { id: "settings", label: t("Settings") },
  ];

  return (
    <>
      <PanelSection>
        <PanelSectionRow>
          {/* DialogButtons in a Focusable: plain <button>s are skipped by gamepad navigation. */}
          <Focusable
            flow-children="horizontal"
            style={{
              display: "flex",
              gap: "8px",
              width: "100%",
            }}
          >
            {tabs.map((t) => (
              <DialogButton
                key={t.id}
                aria-pressed={tab === t.id}
                onClick={() => {
                  setTab(t.id);
                  if (t.id === "games") setCheckRequest((request) => request + 1);
                }}
                style={{
                  flex: "1 1 auto",
                  width: "auto",
                  minWidth: 0,
                  minHeight: "36px",
                  overflowWrap: "anywhere",
                  padding: "0 4px",
                  fontSize: "0.9em",
                  // An underline marks the open tab; a background colour would hide Steam's focus highlight.
                  boxShadow: tab === t.id ? "inset 0 -3px 0 #1a9fff" : "none",
                }}
              >
                {t.label}
              </DialogButton>
            ))}
          </Focusable>
        </PanelSectionRow>
        {checkingCatalog && (
          <PanelSectionRow>
            <div role="status" style={{ width: "100%" }}>
              <div style={{ color: HIGHLIGHT_YELLOW, fontSize: "0.85em" }}>{t("Checking for mod updates...")}</div>
              <div style={{ height: "6px", marginTop: "4px", borderRadius: "3px", background: "rgba(255,255,255,0.2)", overflow: "hidden" }}>
                <div style={{
                  height: "100%", width: "30%", borderRadius: "3px", background: HIGHLIGHT_YELLOW,
                  animation: "aar-auto-check 1.2s ease-in-out infinite",
                }} />
              </div>
              <style>{"@keyframes aar-auto-check { from { transform: translateX(-100%); } to { transform: translateX(340%); } }"}</style>
            </div>
          </PanelSectionRow>
        )}
        {offlineMode && (
          <PanelSectionRow>
            <div role="status" style={{ fontSize: "0.85em", opacity: 0.85 }}>
              🛡️ {t("Offline mode: no internet connections")}
            </div>
          </PanelSectionRow>
        )}
      </PanelSection>
      {/* The Games tab stays mounted while hidden so scans and mod changes carry on, but its buttons
          must leave Steam's navigation: otherwise the D-pad gets stuck on the other tabs. */}
      <Focusable
        style={{ display: tab === "games" ? "block" : "none" }}
        {...{ childFocusDisabled: tab !== "games" }}
      >
        <GamesTab dataRevision={dataRevision} hiddenRevision={hiddenRevision} scanRequest={scanRequest} offlineMode={offlineMode} />
      </Focusable>
      {tab === "mods" && (
        <ModsTab onDataChanged={onDataChanged} />
      )}
      {tab === "settings" && (
        <SettingsTab onDataChanged={onDataChanged} onHiddenChanged={() => setHiddenRevision((revision) => revision + 1)} />
      )}
    </>
  );
}

export default definePlugin(() => ({
  name: PLUGIN_NAME,
  titleView: (
    <div className={staticClasses.Title}>
      {PLUGIN_NAME} <span style={{ fontSize: "0.7em", opacity: 0.7 }}>{PLUGIN_VERSION}</span>
    </div>
  ),
  content: <Content />,
  icon: <span aria-hidden="true">AR</span>,
}));
