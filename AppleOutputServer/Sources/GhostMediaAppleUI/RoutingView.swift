import GhostMediaProtocolBridge
import SwiftUI

/// Which computer uses what of which other one. Only the hub changes it.
public struct RoutingView: View {
    private let service: (any RoutingService)?
    @State private var picture: RoutePicture?
    @State private var selected: Int?
    @State private var hovered: Int?

    public init(service: (any RoutingService)?) { self.service = service }

    public var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            if let picture {
                ScrollView { RoutePictureView(picture: picture, selected: $selected, hovered: $hovered) }
                Text(hint(picture)).font(.callout).foregroundStyle(.secondary).lineLimit(2, reservesSpace: true)
            } else {
                ContentUnavailableView(
                    "No group yet", systemImage: "point.3.connected.trianglepath.dotted",
                    description: Text("The connections appear here once this Mac is paired."))
            }
        }
        .padding(12)
        .frame(minWidth: 560, idealWidth: 760, minHeight: 320, idealHeight: 560)
        .task {
            while !Task.isCancelled {
                show(service?.routing())
                try? await Task.sleep(for: .milliseconds(500))
            }
        }
    }

    private func show(_ status: RoutingStatus?) {
        guard status != picture?.status else { return }
        let next = status.map(RoutePicture.init)
        if next?.lines.map(\.routes) != picture?.lines.map(\.routes) { (selected, hovered) = (nil, nil) }
        picture = next
    }

    private func hint(_ picture: RoutePicture) -> String {
        if let line = hovered ?? selected, picture.lines.indices.contains(line) { return picture.lines[line].text }
        let hub = picture.status.rules.group.hub?.label ?? "the hub"
        return "Point at a line to see what it connects. Connections are changed on \(hub)."
    }
}

struct RoutePictureView: View {
    let picture: RoutePicture
    @Binding var selected: Int?
    @Binding var hovered: Int?
    @State private var width: CGFloat = 720
    @FocusState private var isFocused: Bool

    var body: some View {
        let layout = picture.layout(width: width)
        ZStack(alignment: .topLeading) {
            ForEach(layout.cards, id: \.member) { card($0.member, $0.area) }
            Canvas { context, _ in draw(layout, in: &context) }.accessibilityHidden(true)
            ForEach(picture.ports) { pill($0, layout.areas[$0.port] ?? .zero) }
        }
        .frame(maxWidth: .infinity, minHeight: layout.height, maxHeight: layout.height, alignment: .topLeading)
        .onGeometryChange(for: CGFloat.self) { $0.size.width } action: { width = $0 }
        .contentShape(Rectangle())
        .onContinuousHover {
            if case .active(let point) = $0 { hovered = picture.line(at: point, in: layout) } else { hovered = nil }
        }
        .onTapGesture { point in
            selected = picture.line(at: point, in: layout)
            isFocused = true
        }
        .focusable()
        .focusEffectDisabled()
        .focused($isFocused)
        .onMoveCommand { choose($0) }
        .accessibilityElement(children: .contain)
        .accessibilityLabel("Connections")
        .accessibilityChildren {
            ForEach(picture.lines.indices, id: \.self) { Text(picture.lines[$0].text) }
            ForEach(picture.ports) { Text("\(picture.name($0.port.member)): \(Self.label($0))") }
        }
    }

    private func choose(_ direction: MoveCommandDirection) {
        guard !picture.lines.isEmpty else { return }
        let step = direction == .up || direction == .left ? -1 : 1
        let next = selected.map { $0 + step } ?? (step > 0 ? 0 : picture.lines.count - 1)
        selected = (next + picture.lines.count) % picture.lines.count
    }

    private func card(_ member: UInt32, _ area: CGRect) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(picture.title(member)).font(.headline).lineLimit(1)
                .foregroundStyle(picture.status.rules.known[Int(member)].isReached ? .primary : .secondary)
            HStack {
                Text("What \(picture.name(member)) sends")
                Spacer()
                Text("What \(picture.name(member)) receives")
            }
            .font(.callout).foregroundStyle(.secondary).lineLimit(1)
        }
        .padding(.horizontal, 14).padding(.top, 9)
        .frame(width: area.width, height: area.height, alignment: .topLeading)
        .background(Color(nsColor: .controlBackgroundColor), in: RoundedRectangle(cornerRadius: 8))
        .overlay(RoundedRectangle(cornerRadius: 8).stroke(Color(nsColor: .separatorColor)))
        .offset(x: area.minX, y: area.minY)
    }

    static func label(_ port: RoutePicture.Port) -> String {
        switch port.condition {
        case .stopped: port.label + " – stopped"
        case .notPermitted: port.label + " – needs permission"
        case .missing: port.label + " – missing"
        case .ready, .unknown, .away: port.label
        }
    }

    private func pill(_ port: RoutePicture.Port, _ area: CGRect) -> some View {
        let isReady = port.condition == .ready
        return Text(Self.label(port)).font(.callout).lineLimit(1)
            .foregroundStyle(isReady ? .primary : .secondary)
            .padding(.horizontal, 12)
            .frame(width: area.width, height: area.height, alignment: port.isLeft ? .leading : .trailing)
            .background(Color(nsColor: .quaternarySystemFill), in: RoundedRectangle(cornerRadius: 6))
            .overlay(alignment: port.isLeft ? .trailing : .leading) {
                Circle().fill(isReady ? Self.color(port.port.kind) : Self.waiting)
                    .frame(width: 10, height: 10).offset(x: port.isLeft ? 5 : -5)
            }
            .help(Self.label(port))
            .offset(x: area.minX, y: area.minY)
    }

    private func draw(_ layout: RoutePicture.Layout, in context: inout GraphicsContext) {
        for (index, line) in picture.lines.enumerated() {
            let isStrong = index == (hovered ?? selected)
            let isReady = line.condition == .ready
            let color = isReady ? Self.color(line.from.kind) : Self.waiting
            let points = picture.curve(line, in: layout)
            var path = Path()
            path.move(to: points[0])
            path.addCurve(to: points[3], control1: points[1], control2: points[2])
            context.stroke(path, with: .color(color), style: StrokeStyle(
                lineWidth: isStrong ? 5 : 2, dash: isReady ? [] : [6, 4]))
            let size: CGFloat = isStrong ? 18 : 13
            // Every line ends level, so its arrow lies flat, with the tip at the edge of the dot.
            func arrow(_ end: CGPoint, pointsRight: Bool) {
                let back: CGFloat = pointsRight ? -1 : 1
                let tip = CGPoint(x: end.x + back * 5, y: end.y)
                var head = Path()
                head.move(to: tip)
                head.addLine(to: CGPoint(x: tip.x + back * size, y: tip.y - size * 0.6))
                head.addLine(to: CGPoint(x: tip.x + back * size, y: tip.y + size * 0.6))
                head.closeSubpath()
                context.fill(head, with: .color(color))
            }
            arrow(points[3], pointsRight: !line.goesBothWays)
            if line.goesBothWays { arrow(points[0], pointsRight: false) }
        }
    }

    private static let waiting = Color.gray
    /// The same as on Windows.
    private static func color(_ kind: DeviceKind) -> Color {
        func rgb(_ r: Double, _ g: Double, _ b: Double) -> Color { Color(red: r / 255, green: g / 255, blue: b / 255) }
        return switch kind {
        case .sound: rgb(46, 110, 214)
        case .microphone: rgb(196, 64, 92)
        case .camera: rgb(126, 76, 190)
        case .input: rgb(24, 134, 110)
        case .clipboard: rgb(176, 106, 16)
        case .screen: rgb(90, 90, 100)
        }
    }
}
