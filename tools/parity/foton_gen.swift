// SPDX-License-Identifier: MPL-2.0
// The reference for fm1-decks' packets: a scenario run through Foton's own DJLinkSimulator and encoders
// (Sources/FotonCore, compiled in with this file by tools/parity/run.sh). Prints one line per packet:
//   <port> <hex>                    a packet the decks send (status 50002, position / beat 50001, keep-alive 50000)
//   = <parsed>                      the same bytes read back by DJLink.parse (the C parser must agree)
// Scenario lines (tests/parity/*.txt), times in seconds:
//   deck N BPM SECONDS RBID          a deck with Foton's makeTrack track (key 8A, a memory point at 0)
//   master N | handoff N|- | syncn N
//   at T play N | pause N | pitch N P | seek N MS | reverse N 0|1 | onair N 0|1 | cue N MS|-
//   at T loop N START END 0|1 | noloop N
//   set N FLAG VALUE                 synced, bpmonly, vinyl, slip, mt, keyshift, fader (P|-), jog, cueplay
//   at T emit                        DJLinkSimulator.packets(at: T), encoded
//   keepalive NAME DEV TYPE          a keep-alive (MAC 02:46:54:4e:00:DEV, IP 192.168.1.DEV)
//   control KIND FROM [YIELDED]      sync_on, sync_off, master, request, response
//   key NAME PITCH MT                DJKey(name:).atTempo(pitch:masterTempo:).bytes, or "nil"
//   pdb FILE | anlz FILE             a database / analysis file read by Foton (tracks, the grid): see dump()
import Foundation

@main struct FotonGen {
    static func hex(_ b: [UInt8]) -> String { b.map { String(format: "%02x", $0) }.joined() }
    static func f(_ d: Double) -> String { String(format: "%.6f", d) }
    static func opt(_ v: Int?) -> String { v.map(String.init) ?? "nil" }
    static func optd(_ v: Double?) -> String { v.map(f) ?? "nil" }

    static func parsed(_ b: [UInt8]) -> String {
        if let c = DJLink.parseControl(b) {
            switch c {
            case .syncMode(let from, let on): return "C \(on ? "sync_on" : "sync_off") \(from)"
            case .becomeMaster(let from): return "C master \(from)"
            case .masterHandoffRequest(let from): return "C request \(from)"
            case .masterHandoffResponse(let from, let y): return "C response \(from) \(y ? 1 : 0)"
            }
        }
        guard let p = DJLink.parse(b) else { return "none" }
        switch p {
        case .announcement(let a): return "A \(a.name)|\(a.number)|\(a.ip)"
        case .beat(let x): return "B \(x.device) \(f(x.bpm)) \(f(x.pitch)) \(x.beatInBar) \(x.nextBeatMs)"
        case .position(let x):
            return "P \(x.device) \(x.trackLengthSeconds) \(x.positionMs) \(f(x.pitch)) \(optd(x.effectiveBPM))"
        case .status(let s):
            let key = s.key.map { $0.bytes.map { String($0) }.joined(separator: ",") } ?? "nil"
            let loop = s.loopStartMs.map { "\($0),\(s.loopEndMs ?? 0),\(s.loopBeats)" } ?? "nil"
            return "S \(s.device) \(s.name)|\(s.trackSourcePlayer) \(s.trackSlot) \(s.trackType) \(s.rekordboxID) "
                + "\(s.playState) \(s.isPlaying ? 1 : 0)\(s.isMaster ? 1 : 0)\(s.isSynced ? 1 : 0)\(s.isOnAir ? 1 : 0) "
                + "\(f(s.pitch)) \(optd(s.bpm)) \(opt(s.beat)) \(s.beatInBar) \(opt(s.beatsToCue)) \(s.syncNumber) "
                + "\(opt(s.masterHandoffTo)) \(s.isBpmOnlySynced ? 1 : 0) \(optd(s.faderPitch)) "
                + "\(s.isReverse ? 1 : 0)\(s.isVinyl ? 1 : 0)\(s.isSlipping ? 1 : 0)\(s.isJogHeld ? 1 : 0)"
                + "\(s.masterTempo ? 1 : 0) \(key) \(s.keyShiftCents) \(loop)"
        }
    }

    static func port(_ p: DJLink.Packet) -> Int {
        switch p {
        case .status: return 50002
        case .announcement: return 50000
        default: return 50001
        }
    }

    static func out(_ port: Int, _ b: [UInt8]) {
        print("\(port) \(hex(b))")
        print("= \(parsed(b))")
    }

    static func main() {
        let path = CommandLine.arguments[1]
        let text = try! String(contentsOfFile: path, encoding: .utf8)
        var decks: [DJLinkSimulator.Deck] = []
        var master = 0
        var sim: DJLinkSimulator?
        func s() -> DJLinkSimulator {
            if sim == nil {
                sim = DJLinkSimulator(decks: decks, master: master)
                sim!.playerName = "DJ-FM 1500"
            }
            return sim!
        }
        for raw in text.split(separator: "\n") {
            let line = raw.hasPrefix("#") ? "" : raw   // (comments: whole lines; "#" is a sharp in keys)
            var w = line.split(separator: " ").map(String.init)
            guard !w.isEmpty else { continue }
            var time = 0.0
            if w[0] == "at" { time = Double(w[1])!; w.removeFirst(2) }
            let n = w.count > 1 ? Int(w[1]) ?? 0 : 0
            switch w[0] {
            case "deck":
                let t = DJLinkSimulator.makeTrack("Track \(n)", "Foton", bpm: Double(w[2])!, seconds: Int(w[3])!)
                decks.append(DJLinkSimulator.Deck(number: n, rekordboxID: Int(w[4])!, track: t, since: 0))
            case "master": master = n; if sim != nil { sim!.masterDeck = n }
            case "handoff": _ = s(); sim!.masterHandoffTo = Int(w[1])
            case "syncn": _ = s(); sim!.syncNumber = n
            case "play": _ = s(); sim!.setPlaying(n, true, at: time)
            case "pause": _ = s(); sim!.setPlaying(n, false, at: time)
            case "pitch": _ = s(); sim!.setPitch(n, Double(w[2])!, at: time)
            case "seek": _ = s(); sim!.seek(n, toMs: Int(w[2])!, at: time)
            case "reverse": _ = s(); sim!.setReverse(n, w[2] == "1", at: time)
            case "onair": _ = s(); sim!.setOnAir(n, w[2] == "1")
            case "cue": _ = s(); sim!.setCuePoint(n, Double(w[2]))
            case "loop": _ = s(); sim!.setLoop(n, startMs: Double(w[2])!, endMs: Double(w[3])!, active: w[4] == "1", at: time)
            case "noloop": _ = s(); sim!.setLoop(n, startMs: nil, endMs: nil, active: false, at: time)
            case "set":
                _ = s()
                let v = w[3]
                sim!.update(n) { d in
                    switch w[2] {
                    case "synced": d.synced = v == "1"
                    case "bpmonly": d.bpmSyncOnly = v == "1"
                    case "vinyl": d.vinyl = v == "1"
                    case "slip": d.slip = v == "1"
                    case "mt": d.masterTempo = v == "1"
                    case "keyshift": d.keyShift = Int(v)!
                    case "fader": d.faderPitch = Double(v)
                    case "jog": d.jogHeld = v == "1"
                    case "cueplay": d.cuePlaying = v == "1"
                    default: fatalError("set \(w[2])")
                    }
                }
            case "emit":
                _ = s()
                for p in sim!.packets(at: time) { out(port(p), DJLink.encode(p)) }
            case "keepalive":
                let dev = Int(w[2])!
                out(50000, DJLink.keepAlive(name: w[1].replacingOccurrences(of: "_", with: " "), device: dev,
                                            mac: [0x02, 0x46, 0x54, 0x4E, 0, UInt8(dev)], ip: [192, 168, 1, UInt8(dev)],
                                            deviceType: UInt8(w[3])!))
            case "control":
                let from = Int(w[2])!
                let c: DJLinkControl
                switch w[1] {
                case "sync_on": c = .syncMode(from: from, on: true)
                case "sync_off": c = .syncMode(from: from, on: false)
                case "master": c = .becomeMaster(from: from)
                case "request": c = .masterHandoffRequest(from: from)
                default: c = .masterHandoffResponse(from: from, yielded: w[3] == "1")
                }
                out(50001, DJLink.encode(c, name: "DJ-FM 1500"))
            case "key":
                let k = DJKey(name: w[1])?.atTempo(pitch: Double(w[2])!, masterTempo: w[3] == "1")
                print("K \(w[1]) \(w[2]) \(w[3]) \(k.map { $0.bytes.map { String($0) }.joined(separator: ",") } ?? "nil")")
            case "pdb": dumpPDB(w[1])
            case "anlz": dumpANLZ(w[1])
            default: fatalError("line: \(line)")
            }
        }
    }

    // MARK: rekordbox files, as Foton reads them

    static func dumpPDB(_ file: String) {
        let pdb = try! RekordboxPDB(data: Data(contentsOf: URL(fileURLWithPath: file)))
        for id in pdb.tracks.keys.sorted() {
            let t = pdb.tracks[id]!
            print("T \(t.id)|\(t.title)|\(t.artist)|\(t.key)|\(f(t.bpm))|\(t.durationSeconds)|\(t.analyzePath)")
        }
    }

    static func dumpANLZ(_ file: String) {
        let b = [UInt8](try! Data(contentsOf: URL(fileURLWithPath: file)))
        var t = TrackMetadata()
        ANLZ.load(dat: b, ext: nil, into: &t)
        print("G \(t.beatGrid.count)")
        for e in t.beatGrid { print("g \(e.beatInBar) \(f(e.bpm)) \(e.timeMs)") }
        for c in t.cues where c.hotCue == 0 { print("c \(c.positionMs)") }
        let w = t.waveformPreview
        if !w.isEmpty { print("w \(w.count) " + w.map { String($0) }.joined(separator: ",")) }
    }
}
