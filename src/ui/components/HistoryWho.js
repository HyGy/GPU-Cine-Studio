.pragma library
// Who made a step of the undo history. A person without a name is the one at
// this computer; a named person is another user of a shared project.
function name(r) { return r.source === "ai" ? (r.clientName || "AI") : (r.clientName || "You") }
function key(r) { return (r.source === "ai" ? "ai:" : "user:") + name(r) }
