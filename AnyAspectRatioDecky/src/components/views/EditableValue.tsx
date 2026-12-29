import { DialogButton } from "@decky/ui";
import { editInDialog } from "../modals/TextInputModal";
import { t } from "../../i18n";

/** A value shown as a button; pressing it edits the value in a dialog, and OK commits it. */
export function EditableValue({
  label,
  value,
  onCommit,
  numeric = false,
  disabled = false,
  placeholder,
}: {
  label?: string;
  value: string;
  onCommit: (value: string) => void;
  numeric?: boolean;
  disabled?: boolean;
  placeholder?: string;
}) {
  const edit = async () => {
    const next = await editInDialog(label ?? t("Edit"), value, numeric);
    if (next !== null && next !== value) onCommit(next);
  };
  return (
    <div style={{ width: "100%", paddingBottom: label ? "8px" : undefined }}>
      {label && <div style={{ fontSize: "0.85em", opacity: 0.8, marginBottom: "4px" }}>{label}</div>}
      <DialogButton
        disabled={disabled}
        onClick={edit}
        style={{
          width: "100%",
          minWidth: 0,
          minHeight: "36px",
          padding: "6px 12px",
          textAlign: "left",
          overflowWrap: "anywhere",
          whiteSpace: "pre-wrap",
        }}
      >
        {value || <span style={{ opacity: 0.7 }}>{placeholder ?? t("Not set")}</span>}
      </DialogButton>
    </div>
  );
}
