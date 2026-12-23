// swift-tools-version: 6.2

import PackageDescription

let package = Package(
    name: "GhostMedia",
    platforms: [
        .macOS(.v14),
        .iOS(.v17),
    ],
    products: [
        .library(name: "GhostMediaCore", targets: ["GhostMediaCore"]),
        .library(name: "GhostMediaRuntime", targets: ["GhostMediaRuntime"]),
        .library(name: "GhostMediaProtocolBridge", targets: ["GhostMediaProtocolBridge"]),
        .library(name: "GhostMediaAppleCore", targets: ["GhostMediaAppleCore"]),
        .library(name: "GhostMediaAppleSecurity", targets: ["GhostMediaAppleSecurity"]),
        .library(name: "GhostMediaAppleUI", targets: ["GhostMediaAppleUI"]),
        .library(name: "GhostMediaAudio", targets: ["GhostMediaAudio"]),
        .executable(name: "GhostMediaAppleHarness", targets: ["GhostMediaAppleHarness"]),
        .library(name: "GhostMediaReceiver", targets: ["GhostMediaReceiver"]),
        .executable(name: "GhostMediaReceiverTool", targets: ["GhostMediaReceiverTool"]),
        .executable(name: "GhostMediaAudioProbe", targets: ["GhostMediaAudioProbe"]),
        .executable(name: "GhostMediaWinControlProbe", targets: ["GhostMediaWinControlProbe"]),
        .executable(name: "GhostMediaMac", targets: ["GhostMediaMac"]),
    ],
    dependencies: [
        .package(
            url: "https://github.com/krzyzanowskim/OpenSSL-Package.git",
            exact: "3.6.3000"
        ),
    ],
    targets: [
        .target(
            name: "GhostMediaCore",
            path: "shared",
            exclude: ["CMakeLists.txt", "tests"],
            sources: ["core"],
            publicHeadersPath: "include",
            cxxSettings: [.headerSearchPath("include")]
        ),
        .target(
            name: "GhostMediaProtocolBridge",
            dependencies: ["GhostMediaCore"],
            path: "AppleOutputServer/Sources/GhostMediaProtocolBridge"
        ),
        .target(
            name: "GhostMediaRuntime",
            dependencies: [
                "GhostMediaCore",
                .product(name: "OpenSSL", package: "OpenSSL-Package"),
            ],
            path: "runtime",
            exclude: ["CMakeLists.txt", "tests"],
            sources: ["core"],
            publicHeadersPath: "include",
            cxxSettings: [.headerSearchPath("include")]
        ),
        .target(
            name: "GhostMediaAppleCore",
            path: "AppleOutputServer/Sources/GhostMediaAppleCore"
        ),
        .target(
            name: "GhostMediaAppleSecurity",
            dependencies: ["GhostMediaProtocolBridge", "GhostMediaRuntime"],
            path: "AppleOutputServer/Sources/GhostMediaAppleSecurity"
        ),
        .target(
            name: "GhostMediaAppleUI",
            dependencies: ["GhostMediaAppleCore", "GhostMediaProtocolBridge"],
            path: "AppleOutputServer/Sources/GhostMediaAppleUI"
        ),
        .target(
            name: "GhostMediaAudioRealtime",
            path: "AppleOutputServer/Sources/GhostMediaAudioRealtime",
            linkerSettings: [.linkedFramework("AudioToolbox")]
        ),
        .target(
            name: "GhostMediaAudio",
            dependencies: ["GhostMediaAudioRealtime", "GhostMediaProtocolBridge"],
            path: "AppleOutputServer/Sources/GhostMediaAudio"
        ),
        .target(
            name: "GhostMediaVideo",
            path: "AppleOutputServer/Sources/GhostMediaVideo"
        ),
        .target(
            name: "GhostMediaCursor",
            path: "AppleOutputServer/Sources/GhostMediaCursor",
            linkerSettings: [.linkedFramework("CoreGraphics"), .linkedFramework("IOKit")]
        ),
        .target(
            name: "GhostMediaInput",
            dependencies: ["GhostMediaCursor", "GhostMediaProtocolBridge"],
            path: "AppleOutputServer/Sources/GhostMediaInput"
        ),
        .target(
            name: "GhostMediaClipboard",
            dependencies: ["GhostMediaProtocolBridge"],
            path: "AppleOutputServer/Sources/GhostMediaClipboard"
        ),
        .target(
            name: "GhostMediaReceiver",
            dependencies: [
                "GhostMediaAppleCore", "GhostMediaAppleSecurity", "GhostMediaAudio",
                "GhostMediaClipboard", "GhostMediaInput", "GhostMediaProtocolBridge", "GhostMediaRuntime",
                "GhostMediaVideo",
            ],
            path: "AppleOutputServer/Sources/GhostMediaReceiver"
        ),
        .executableTarget(
            name: "GhostMediaReceiverTool",
            dependencies: ["GhostMediaAudio", "GhostMediaReceiver"],
            path: "AppleOutputServer/Sources/GhostMediaReceiverTool"
        ),
        .executableTarget(
            name: "GhostMediaAudioProbe",
            dependencies: ["GhostMediaAudio"],
            path: "AppleOutputServer/Sources/GhostMediaAudioProbe"
        ),
        .executableTarget(
            name: "GhostMediaInputGuard",
            dependencies: ["GhostMediaInput", "GhostMediaProtocolBridge"],
            path: "AppleOutputServer/Sources/GhostMediaInputGuard"
        ),
        .executableTarget(
            name: "GhostMediaHeldProbe",
            dependencies: ["GhostMediaInput", "GhostMediaProtocolBridge"],
            path: "AppleOutputServer/Sources/GhostMediaHeldProbe"
        ),
        .executableTarget(
            name: "GhostMediaPointerProbe",
            dependencies: ["GhostMediaInput", "GhostMediaProtocolBridge"],
            path: "AppleOutputServer/Sources/GhostMediaPointerProbe"
        ),
        .executableTarget(
            name: "GhostMediaAppleHarness",
            dependencies: ["GhostMediaProtocolBridge", "GhostMediaAppleSecurity"],
            path: "AppleOutputServer/Sources/GhostMediaAppleHarness"
        ),
        .executableTarget(
            name: "GhostMediaMac",
            dependencies: [
                "GhostMediaAppleCore", "GhostMediaAppleUI", "GhostMediaClipboard",
                "GhostMediaInput", "GhostMediaReceiver",
                "GhostMediaVideo",
            ],
            path: "AppleOutputServer/Sources/GhostMediaMac"
        ),
        .executableTarget(
            name: "GhostMediaWinControlProbe",
            dependencies: ["GhostMediaCore", "GhostMediaRuntime"],
            path: "WinDevice/tools/control_probe"
        ),
        .executableTarget(
            name: "GhostMediaRuntimeTests",
            dependencies: [
                "GhostMediaRuntime",
                .product(name: "OpenSSL", package: "OpenSSL-Package"),
            ],
            path: "runtime/tests"
        ),
        .testTarget(
            name: "GhostMediaAppleCoreTests",
            dependencies: ["GhostMediaAppleCore"],
            path: "AppleOutputServer/Tests/GhostMediaAppleCoreTests"
        ),
        .testTarget(
            name: "GhostMediaAppleUITests",
            dependencies: ["GhostMediaAppleUI", "GhostMediaProtocolBridge"],
            path: "AppleOutputServer/Tests/GhostMediaAppleUITests"
        ),
        .testTarget(
            name: "GhostMediaAudioTests",
            dependencies: ["GhostMediaAudio", "GhostMediaAudioRealtime"],
            path: "AppleOutputServer/Tests/GhostMediaAudioTests"
        ),
        .testTarget(
            name: "GhostMediaVideoTests",
            dependencies: ["GhostMediaVideo"],
            path: "AppleOutputServer/Tests/GhostMediaVideoTests"
        ),
        .testTarget(
            name: "GhostMediaInputTests",
            dependencies: ["GhostMediaInput", "GhostMediaInputGuard", "GhostMediaProtocolBridge"],
            path: "AppleOutputServer/Tests/GhostMediaInputTests"
        ),
        .testTarget(
            name: "GhostMediaClipboardTests",
            dependencies: ["GhostMediaClipboard", "GhostMediaProtocolBridge"],
            path: "AppleOutputServer/Tests/GhostMediaClipboardTests"
        ),
        .testTarget(
            name: "GhostMediaReceiverTests",
            dependencies: [
                "GhostMediaAppleCore", "GhostMediaAppleSecurity", "GhostMediaAudio",
                "GhostMediaClipboard",
                "GhostMediaInput", "GhostMediaProtocolBridge", "GhostMediaReceiver",
                "GhostMediaRuntime", "GhostMediaVideo",
            ],
            path: "AppleOutputServer/Tests/GhostMediaReceiverTests"
        ),
        .testTarget(
            name: "GhostMediaProtocolBridgeTests",
            dependencies: ["GhostMediaProtocolBridge"],
            path: "AppleOutputServer/Tests/GhostMediaProtocolBridgeTests"
        ),
        .testTarget(
            name: "GhostMediaAppleSecurityTests",
            dependencies: ["GhostMediaAppleSecurity", "GhostMediaProtocolBridge"],
            path: "AppleOutputServer/Tests/GhostMediaAppleSecurityTests"
        ),
    ],
    swiftLanguageModes: [.v6],
    cxxLanguageStandard: .cxx20
)
