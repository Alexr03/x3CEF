// What x3CEF adds to a page. Copy this file into a TypeScript project's source folder.

/** The name of the mod whose page this is. Its callbacks are at `https://${GetParentResourceName()}/<name>`. */
declare function GetParentResourceName(): string;

/** What x3cef_send sends: `addEventListener('message', (e: X3CefMessage<{action: 'open'}>) => e.data.action)`. */
type X3CefMessage<T = unknown> = MessageEvent<T>;
