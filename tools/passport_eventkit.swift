// tools/passport_eventkit.swift —— passport_bridge.py 用的小工具：用 EventKit 读今天的提醒事项和日程，
// 以及把一条提醒标成完成 / 未完成。结果以一行 JSON 写到 stdout。
//
// 由 passport_bridge.py 第一次用到时用 swiftc 编译（需要 Xcode 命令行工具），不用手动运行：
//   passport_eventkit status               {"reminders": "...", "calendars": "..."}（只查状态，不弹授权）
//   passport_eventkit reminders [天数]     {"items": [{"id", "t", "due", "done", "ts", "tm"}]} 或 {"error": "denied"}
//                                          天数默认 1（今天）；给 N 时含今天起 N 天内到期的（Paper S3 用）
//   passport_eventkit events [起点 天数]   {"now", "events": [{"s", "dur", "alarm", "t", "loc", "all"}]} 或 {"error": "denied"}
//                                          不给起点：今天、不含全天日程；给起点（当天 0 点的 epoch 秒）时含全天日程（Paper S3 用）
//   passport_eventkit complete <id> <0|1>  {"ok": true} / {"ok": false, "error": "..."}
//
// 第一次读提醒 / 日历时 macOS 会弹授权框（以运行小服务的终端的名义），点「允许」即可。
import EventKit
import Foundation

let store = EKEventStore()
let calendar = Calendar.current

func emit(_ obj: [String: Any]) {
    let data = (try? JSONSerialization.data(withJSONObject: obj, options: [])) ?? Data("{}".utf8)
    FileHandle.standardOutput.write(data)
    FileHandle.standardOutput.write(Data("\n".utf8))
}

func statusName(_ type: EKEntityType) -> String {
    switch EKEventStore.authorizationStatus(for: type) {
    case .notDetermined: return "notDetermined"
    case .restricted: return "restricted"
    case .denied: return "denied"
    case .fullAccess: return "fullAccess"
    case .writeOnly: return "writeOnly"
    default: return "unknown"
    }
}

// 要完整读写权限；还没问过时会弹授权框并等用户点。
func requestAccess(_ type: EKEntityType) -> Bool {
    let sem = DispatchSemaphore(value: 0)
    var granted = false
    let done: (Bool, Error?) -> Void = { ok, _ in
        granted = ok
        sem.signal()
    }
    if type == .reminder {
        store.requestFullAccessToReminders(completion: done)
    } else {
        store.requestFullAccessToEvents(completion: done)
    }
    sem.wait()
    return granted
}

func fetch(_ predicate: NSPredicate) -> [EKReminder] {
    let sem = DispatchSemaphore(value: 0)
    var result: [EKReminder] = []
    store.fetchReminders(matching: predicate) { found in
        result = found ?? []
        sem.signal()
    }
    sem.wait()
    return result
}

func two(_ n: Int) -> String { n < 10 ? "0\(n)" : "\(n)" }

// 今天的提醒：没完成且今天结束前到期的（含逾期），加上今天完成的有到期日的。days > 1 时到期范围放宽到 days 天。
func reminders(days: Int = 1) {
    guard requestAccess(.reminder) else { return emit(["error": "denied"]) }
    let dayStart = calendar.startOfDay(for: Date())
    let dayEnd = calendar.date(byAdding: .day, value: days, to: dayStart)!
    let todayEnd = calendar.date(byAdding: .day, value: 1, to: dayStart)!
    let open = fetch(store.predicateForIncompleteReminders(withDueDateStarting: nil, ending: dayEnd, calendars: nil))
    let done = fetch(store.predicateForCompletedReminders(withCompletionDateStarting: dayStart, ending: todayEnd,
                                                          calendars: nil))
    var rows: [(Date, [String: Any])] = []
    for r in open + done {
        guard let comps = r.dueDateComponents, let due = calendar.date(from: comps), due < dayEnd else { continue }
        var label = ""
        if due < dayStart {   // 逾期：月.日
            let d = calendar.dateComponents([.month, .day], from: due)
            label = "\(d.month ?? 0).\(two(d.day ?? 0))"
        } else if comps.hour != nil {
            let d = calendar.dateComponents([.hour, .minute], from: due)
            label = "\(two(d.hour ?? 0)):\(two(d.minute ?? 0))"
        }
        rows.append((due, ["id": r.calendarItemIdentifier, "t": r.title ?? "", "due": label,
                           "done": r.isCompleted, "ts": Int(due.timeIntervalSince1970), "tm": comps.hour != nil]))
    }
    rows.sort { $0.0 < $1.0 }
    emit(["items": rows.map { $0.1 }])
}

// 今天的日程（不含全天日程），按开始时间排。给了起点时读起点起 days 天，含全天日程。
func events(from: Date? = nil, days: Int = 1) {
    guard requestAccess(.event) else { return emit(["error": "denied"]) }
    let now = Date()
    let dayStart = from ?? calendar.startOfDay(for: now)
    let dayEnd = calendar.date(byAdding: .day, value: days, to: dayStart)!
    let found = store.events(matching: store.predicateForEvents(withStart: dayStart, end: dayEnd, calendars: nil))
        .filter { from != nil || !$0.isAllDay }
        .sorted { $0.startDate < $1.startDate }
    let list: [[String: Any]] = found.map { e in
        var alarm: Any = NSNull()
        if let a = e.alarms?.first {
            if let at = a.absoluteDate {
                alarm = max(0, Int(e.startDate.timeIntervalSince(at) / 60))
            } else {
                alarm = max(0, Int(-a.relativeOffset / 60))
            }
        }
        return ["s": Int(e.startDate.timeIntervalSince1970),
                "dur": max(0, Int(e.endDate.timeIntervalSince(e.startDate) / 60)),
                "alarm": alarm, "t": e.title ?? "", "loc": e.location ?? "", "all": e.isAllDay]
    }
    emit(["now": Int(now.timeIntervalSince1970), "events": list])
}

func complete(_ id: String, _ done: Bool) {
    guard requestAccess(.reminder) else { return emit(["ok": false, "error": "denied"]) }
    guard let r = store.calendarItem(withIdentifier: id) as? EKReminder else {
        return emit(["ok": false, "error": "not_found"])
    }
    r.isCompleted = done
    do {
        try store.save(r, commit: true)
        emit(["ok": true])
    } catch {
        emit(["ok": false, "error": "save"])
    }
}

let args = CommandLine.arguments
switch args.count > 1 ? args[1] : "" {
case "status": emit(["reminders": statusName(.reminder), "calendars": statusName(.event)])
case "reminders" where args.count == 3: reminders(days: min(max(Int(args[2]) ?? 1, 1), 31))
case "reminders": reminders()
case "events" where args.count == 4:
    events(from: Date(timeIntervalSince1970: Double(args[2]) ?? 0), days: min(max(Int(args[3]) ?? 1, 1), 31))
case "events": events()
case "complete" where args.count == 4: complete(args[2], args[3] == "1")
default:
    FileHandle.standardError.write(Data("usage: passport_eventkit status|reminders [days]|events [from days]|complete <id> <0|1>\n".utf8))
    exit(2)
}
