import { DialogButton, Focusable, TextField } from "@decky/ui";
import { INLINE_TEXT_INPUT } from "../../services/platform";
import { editInDialog } from "../modals/TextInputModal";
import { t } from "../../i18n";

const CLEAR_BUTTON_STYLE = { flex: "0 0 auto", minWidth: 0, width: "auto", maxWidth: "50%", padding: "0 8px", height: "36px", fontSize: "14px" };
const FIELD_STYLE = {
  flex: 1, minWidth: 0, display: "flex", alignItems: "center", gap: "8px", padding: "0 10px",
  height: "36px", fontSize: "14px", textAlign: "left" as const,
};

export function ClockIcon() {
  return (
    <svg width="18" height="18" viewBox="0 0 18 18" aria-hidden="true" fill="none" stroke="currentColor" strokeWidth="1.75">
      <circle cx="9" cy="9" r="7.5" />
      <path d="M9 4.5V9l3 2" strokeLinecap="round" strokeLinejoin="round" />
    </svg>
  );
}

function SearchIcon() {
  return (
    <svg width="16" height="16" viewBox="0 0 16 16" aria-hidden="true" style={{ flex: "0 0 auto" }}>
      <circle cx="6.5" cy="6.5" r="5" fill="none" stroke="currentColor" strokeWidth="2" />
      <line x1="10.5" y1="10.5" x2="15" y2="15" stroke="currentColor" strokeWidth="2" strokeLinecap="round" />
    </svg>
  );
}

export function GameFilter({ value, onChange }: { value: string; onChange: (value: string) => void }) {
  const clear = value ? (
    <DialogButton style={CLEAR_BUTTON_STYLE} onClick={() => onChange("")}>
      {t("Clear")}
    </DialogButton>
  ) : null;

  if (INLINE_TEXT_INPUT) {
    return (
      <Focusable flow-children="horizontal" className="aar-filter" style={{ display: "flex", alignItems: "center", gap: "8px", width: "100%" }}>
        <div style={{ flex: 1, minWidth: 0 }}>
          <TextField
            value={value}
            aria-label={t("Filter games by name")}
            onChange={(event) => onChange(event.currentTarget.value)}
          />
        </div>
        {clear}
      </Focusable>
    );
  }

  const edit = async () => {
    const next = await editInDialog(t("Filter games by name"), value);
    if (next !== null) onChange(next.trim());
  };
  return (
    <Focusable flow-children="horizontal" style={{ display: "flex", alignItems: "center", gap: "8px", width: "100%" }}>
      <DialogButton style={FIELD_STYLE} onClick={edit}>
        <SearchIcon />
        <span style={{ flex: 1, minWidth: 0, whiteSpace: "nowrap", overflow: "hidden", textOverflow: "ellipsis" }}>
          {value || t("Filter games by name")}
        </span>
      </DialogButton>
      {clear}
    </Focusable>
  );
}
