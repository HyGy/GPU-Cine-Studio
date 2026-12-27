#pragma once

// Is there a desktop portal that shows file dialogs? Qt's plugin does not find out:
// without one its dialogs close at once, as if cancelled.
bool portalHasFileDialogs();
