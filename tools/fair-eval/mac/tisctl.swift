// Input-source state helper for iso.sh.
//   tisctl list                     every installed source: id, enabled, selected, selectCapable, bundleID, name
//   tisctl register <bundle path>
//   tisctl enable|disable|select <source id>
//   tisctl current
import Carbon
import Foundation

func prop(_ s: TISInputSource, _ k: CFString) -> Any? {
    guard let p = TISGetInputSourceProperty(s, k) else { return nil }
    return Unmanaged<AnyObject>.fromOpaque(p).takeUnretainedValue()
}
func str(_ s: TISInputSource, _ k: CFString) -> String { (prop(s, k) as? String) ?? "" }
func flag(_ s: TISInputSource, _ k: CFString) -> Bool { (prop(s, k) as? Bool) ?? false }
func all() -> [TISInputSource] { TISCreateInputSourceList(nil, true).takeRetainedValue() as! [TISInputSource] }
func find(_ id: String) -> TISInputSource? { all().first { str($0, kTISPropertyInputSourceID) == id } }

let a = CommandLine.arguments
guard a.count >= 2 else { print("usage: tisctl list|current|register <path>|enable|disable|select <id>"); exit(2) }
switch a[1] {
case "list":
    for s in all() {
        print([str(s, kTISPropertyInputSourceID), flag(s, kTISPropertyInputSourceIsEnabled) ? "enabled" : "-",
               flag(s, kTISPropertyInputSourceIsSelected) ? "selected" : "-", flag(s, kTISPropertyInputSourceIsSelectCapable) ? "selectable" : "-",
               str(s, kTISPropertyBundleID), str(s, kTISPropertyLocalizedName)].joined(separator: "\t"))
    }
case "current":
    print(str(TISCopyCurrentKeyboardInputSource().takeRetainedValue(), kTISPropertyInputSourceID))
case "register":
    let st = TISRegisterInputSource(URL(fileURLWithPath: a[2]) as CFURL)
    print("register \(a[2]): \(st)"); exit(st == noErr ? 0 : 1)
case "enable", "disable", "select":
    guard let s = find(a[2]) else { print("no source \(a[2])"); exit(1) }
    let st = a[1] == "enable" ? TISEnableInputSource(s) : a[1] == "disable" ? TISDisableInputSource(s) : TISSelectInputSource(s)
    RunLoop.current.run(until: Date(timeIntervalSinceNow: 2))  // let the text input server take the change
    let now = find(a[2]).map { flag($0, kTISPropertyInputSourceIsEnabled) } ?? false
    print("\(a[1]) \(a[2]): \(st), enabled now: \(now)"); exit(st == noErr ? 0 : 1)
default:
    print("unknown command"); exit(2)
}
