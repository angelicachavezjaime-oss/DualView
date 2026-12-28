import ReplayKit
import SwiftUI
import UIKit

/// The system's own broadcast picker, stretched over a readable label.
/// iOS always shows its confirmation sheet and recording indicator.
struct BroadcastButton: UIViewRepresentable {
    let title: String
    let microphone: Bool

    func makeUIView(context: Context) -> PickerContainer { PickerContainer() }
    func updateUIView(_ view: PickerContainer, context: Context) {
        view.setTitle(title)
        view.showMicrophone(microphone)
    }

    final class PickerContainer: UIView {
        private let picker = RPSystemBroadcastPickerView(frame: .zero)
        private let label = UILabel()

        init() {
            super.init(frame: .zero)
            layer.cornerRadius = 12
            label.textAlignment = .center
            label.font = .preferredFont(forTextStyle: .headline)
            label.adjustsFontForContentSizeCategory = true
            label.textColor = .systemBackground
            label.isAccessibilityElement = false
            picker.showsMicrophoneButton = false
            picker.preferredExtension = PickerContainer.extensionID()
            addSubview(label)
            addSubview(picker)
        }
        @available(*, unavailable) required init?(coder: NSCoder) { fatalError("not used") }

        /// Adds the system's own microphone button to its broadcast sheet.
        func showMicrophone(_ shown: Bool) { picker.showsMicrophoneButton = shown }

        func setTitle(_ title: String) {
            label.text = title
            systemButton?.accessibilityLabel = title
        }

        override func tintColorDidChange() {
            super.tintColorDidChange()
            backgroundColor = tintColor
        }

        override func layoutSubviews() {
            super.layoutSubviews()
            backgroundColor = tintColor
            label.frame = bounds
            picker.frame = bounds
            systemButton?.frame = picker.bounds
            systemButton?.setImage(nil, for: .normal)
            systemButton?.accessibilityLabel = label.text
        }

        private var systemButton: UIButton? { picker.subviews.compactMap { $0 as? UIButton }.first }

        /// Sideloading tools rename bundle identifiers, so read the real one.
        static func extensionID() -> String? {
            guard let folder = Bundle.main.builtInPlugInsURL,
                  let items = try? FileManager.default.contentsOfDirectory(at: folder, includingPropertiesForKeys: nil) else { return nil }
            return items.first { $0.pathExtension == "appex" }.flatMap { Bundle(url: $0)?.bundleIdentifier }
        }
    }
}
