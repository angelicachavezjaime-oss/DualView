import SwiftUI

@main
struct DualViewApp: App {
    @StateObject private var model = AppModel()
    @Environment(\.scenePhase) private var phase

    var body: some Scene {
        WindowGroup {
            HomeView()
                .environmentObject(model)
                .onOpenURL { model.open($0) }
                .onAppear { model.cameForward() }
                .onChange(of: phase) { phase in
                    if phase == .active { model.cameForward() } else if phase == .background { model.wentAway() }
                }
        }
    }
}
