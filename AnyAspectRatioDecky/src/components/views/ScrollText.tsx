import { Focusable } from "@decky/ui";
import { type ReactNode, useRef } from "react";

const scrolls = (node: HTMLElement) =>
  node.scrollHeight > node.clientHeight + 1 && /auto|scroll/.test(getComputedStyle(node).overflowY);

/**
 * Long text the D-pad scrolls half a screen at a time. Without its own up/down handlers Steam jumps
 * straight to the end of a page whose last control is above the text.
 */
export function ScrollText({ children }: { children: ReactNode }) {
  const text = useRef<HTMLDivElement>(null);
  const scroll = (direction: 1 | -1) => () => {
    let box = text.current?.parentElement;
    while (box && !scrolls(box)) box = box.parentElement;
    // Without a height the text is on a hidden tab: let the focus leave it.
    if (!box || !text.current?.offsetHeight) return false;
    const view = box.getBoundingClientRect();
    const content = text.current.getBoundingClientRect();
    const hidden = direction > 0 ? content.bottom - view.bottom : view.top - content.top;
    if (hidden <= 1) return false;
    box.scrollBy({ top: direction * Math.min(hidden, box.clientHeight / 2), behavior: "smooth" });
    return true;
  };
  return (
    <Focusable ref={text} style={{ width: "100%" }} {...{ focusable: true, onMoveUp: scroll(-1), onMoveDown: scroll(1) }}>
      {children}
    </Focusable>
  );
}
