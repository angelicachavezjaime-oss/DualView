import SwiftUI

@main
struct DualViewApp: App {
    @StateObject private var model = AppModel()

    var body: some Scene {
        WindowGroup {
            HomeView()
                .environmentObject(model)
                .onOpenURL { model.open($0) }
        }
    }
}
