// SPDX-License-Identifier: MPL-2.0
// Foton's own dbserver client (Sources/FotonCore/DBServer.swift) against app/tests/dbsrv_test.c: what Foton reads of
// a track the FM-1 has loaded (tools/dbsrv_test.sh). Prints it, one fact a line.
import Foundation
import FotonCore

@main
struct DBClient {
    static func main() throws {
        // [QUERY_PORT [IP PLAYER ID]]: the test's server by default; an FM-1 on the network with "12523 IP PLAYER ID"
        let a = Array(CommandLine.arguments.dropFirst())
        let port = UInt16(a.first ?? "22523") ?? 22523
        let ip = a.count > 1 ? a[1] : "127.0.0.1"
        let player = a.count > 2 ? Int(a[2]) ?? 2 : 2, id = a.count > 3 ? Int(a[3]) ?? 7 : 7
        let t = try DBServerClient.fetch(ip: ip, key: TrackKey(player: player, slot: 3, trackType: 1, rekordboxID: id),
                                         device: 1, queryPort: port)
        print("title \(t.title)")
        print("artist \(t.artist)")
        print("album \(t.album)")
        print("duration \(t.durationSeconds)")
        print("bpm \(t.bpm ?? -1)")
        print("key \(t.key)")
        print("beats \(t.beatGrid.count)")
        for i in [0, 1, 2, 3, 4, t.beatGrid.count - 1] where i < t.beatGrid.count {
            let b = t.beatGrid[i]
            print("beat \(i) bar \(b.beatInBar) bpm \(b.bpm) ms \(b.timeMs)")
        }
        print("cues \(t.cues.map { "\($0.positionMs)" }.joined(separator: " "))")
        print("preview \(t.waveformPreview.count) \(t.waveformPreview.prefix(8).map(String.init).joined(separator: " "))")
        print("detail \(t.waveformDetail.count) color \(t.colorWaveform.count) structure \(t.structure?.phrases.count ?? 0)")
        print("color \(t.colorWaveform.prefix(4).map(String.init).joined(separator: " ")) ... \(t.colorWaveform.last.map(String.init) ?? "")")
        print("phrases \(t.structure?.phrases.map { "\($0.startBeat)-\($0.endBeat)" }.joined(separator: " ") ?? "")")
        do {
            _ = try DBServerClient.fetch(ip: ip, key: TrackKey(player: player, slot: 3, trackType: 1, rekordboxID: 0x7FFF_FFF0),
                                         device: 1, queryPort: port)
            print("missing: found?!")
        } catch {
            print("missing: \(error)")
        }
    }
}
