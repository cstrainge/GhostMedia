import GhostMediaProtocolBridge
import SwiftUI

/// Where the monitors of this Mac and its client stand.
public protocol DeskService: Sendable {
    /// Nil until the client has been here once.
    var desk: Desk? { get }
    /// Whether the client can be told of a change now. Otherwise it is told when it is back.
    var isClientHere: Bool { get }
    /// Moves the client. The point is the top left of its monitors, as `Desk.layout` counts.
    func moveClient(x: Int32, y: Int32)
}

/// Lets the user put the client where it stands on the desk.
public struct ArrangementView: View {
    private static let size = CGSize(width: 640, height: 380)
    private static let crossingColor = Color(red: 1, green: 176 / 255, blue: 32 / 255)
    private static let ownColor = Color(red: 0, green: 121 / 255, blue: 107 / 255)
    private static let clientColor = Color(red: 84 / 255, green: 76 / 255, blue: 196 / 255)
    private static let awayColor = Color(red: 117 / 255, green: 117 / 255, blue: 122 / 255)

    private let service: (any DeskService)?
    private let clientName: String

    @State private var desk: Desk?
    @State private var isClientHere = false
    @State private var drag: CGSize?
    @FocusState private var isFocused: Bool

    public init(service: (any DeskService)?, clientName: String) {
        self.service = service
        self.clientName = clientName
        _desk = State(initialValue: service?.desk)
        _isClientHere = State(initialValue: service?.isClientHere ?? false)
    }

    public var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            if let desk, let picture = DeskPicture(desk: desk, size: Self.size) {
                Text("Drag \(clientName) to where it stands on your desk. The mouse crosses at "
                    + "the yellow edges.")
                    .fixedSize(horizontal: false, vertical: true)
                drawing(picture)
                Text(isClientHere
                    ? "Use this Mac's own mouse here, or arrange them on the client instead."
                    : "\(clientName) isn't connected. It gets your changes when it is back.")
                    .font(.callout).foregroundStyle(.secondary)
            } else {
                ContentUnavailableView(
                    "No client yet", systemImage: "display.2",
                    description: Text("Connect a client once, and its monitors appear here."))
                    .frame(width: Self.size.width, height: Self.size.height)
            }
        }
        .padding(20)
        .fixedSize()
        .task {
            // The client may move things too, or unplug a monitor.
            while !Task.isCancelled {
                refresh()
                try? await Task.sleep(for: .milliseconds(250))
            }
        }
    }

    private func drawing(_ picture: DeskPicture) -> some View {
        ZStack(alignment: .topLeading) {
            ForEach(picture.own, id: \.number) { shape in
                monitor(shape, name: "This Mac", color: Self.ownColor)
            }
            if let drag, let preview = picture.afterDrop(picture.dropPoint(after: drag)),
                let dropped = DeskPicture(desk: preview, size: Self.size)
            {
                ForEach(dropped.client, id: \.number) { shape in
                    Rectangle()
                        .strokeBorder(.secondary, style: StrokeStyle(lineWidth: 2, dash: [6, 4]))
                        .frame(width: shape.frame.width, height: shape.frame.height)
                        .offset(x: shape.frame.minX, y: shape.frame.minY)
                }
            }
            if drag == nil {
                Path { path in
                    for line in picture.crossings {
                        path.move(to: line.from)
                        path.addLine(to: line.to)
                    }
                }
                .stroke(Self.crossingColor, style: StrokeStyle(lineWidth: 5, lineCap: .round))
                .zIndex(2)
                .allowsHitTesting(false)
            }
            ZStack(alignment: .topLeading) {
                ForEach(picture.client, id: \.number) { shape in
                    monitor(
                        shape, name: clientName,
                        color: isClientHere ? Self.clientColor : Self.awayColor)
                }
            }
            .offset(drag ?? .zero)
            .opacity(drag == nil ? 1 : 0.8)
            .zIndex(1)
            .gesture(
                DragGesture(coordinateSpace: .global)
                    .onChanged { drag = $0.translation }
                    .onEnded { move(to: picture.dropPoint(after: $0.translation)) })
        }
        .frame(width: Self.size.width, height: Self.size.height, alignment: .topLeading)
        .background(.quaternary.opacity(0.5), in: RoundedRectangle(cornerRadius: 8))
        .clipShape(RoundedRectangle(cornerRadius: 8))
        .focusable()
        .focused($isFocused)
        .onMoveCommand { direction in
            let edge: InputEdge? =
                switch direction {
                case .left: .left
                case .right: .right
                case .up: .top
                case .down: .bottom
                @unknown default: nil
                }
            if let edge { move(to: picture.dropPoint(toward: edge)) }
        }
        .accessibilityElement()
        .accessibilityLabel(
            "\(clientName) stands \(Self.side(picture.desk.place.edge)) this Mac")
        .accessibilityHint("Use the arrow keys to move it to another side.")
    }

    private func monitor(_ shape: DeskPicture.Shape, name: String, color: Color) -> some View {
        RoundedRectangle(cornerRadius: 4)
            .fill(color)
            .strokeBorder(.white.opacity(0.7), lineWidth: 1)
            .overlay {
                VStack(spacing: 2) {
                    Text(name).font(.callout.bold())
                    Text("\(shape.number)").font(.title2.bold())
                    Text("\(String(shape.monitor.pixelWidth)) x \(String(shape.monitor.pixelHeight))")
                        .font(.caption).monospacedDigit()
                }
                .foregroundStyle(.white)
                .lineLimit(1)
                .minimumScaleFactor(0.5)
                .padding(4)
            }
            .frame(width: shape.frame.width, height: shape.frame.height)
            .offset(x: shape.frame.minX, y: shape.frame.minY)
    }

    private static func side(_ edge: InputEdge) -> String {
        switch edge {
        case .left: "to the left of"
        case .right: "to the right of"
        case .top: "above"
        case .bottom: "below"
        }
    }

    private func move(to point: (x: Int32, y: Int32)) {
        drag = nil
        service?.moveClient(x: point.x, y: point.y)
        refresh()
    }

    private func refresh() {
        guard let service else { return }
        if desk != service.desk { desk = service.desk }
        if isClientHere != service.isClientHere { isClientHere = service.isClientHere }
    }
}
