import Foundation
import Security

public protocol SecureValueStore: Sendable {
    func data(for key: String) throws -> Data?
    func set(_ data: Data, for key: String) throws
}

public enum SecureStoreError: Error, Equatable, Sendable {
    case keychainStatus(OSStatus)
    case invalidStoredValue(String)
}

/// Uses the login keychain: encrypted, never synchronized to iCloud, and limited by default
/// to the signed app that created the item. The data-protection keychain would also keep
/// items off backups and migrated Macs (docs/02 section 4), but refuses an app that has no
/// provisioning profile, so moving there waits for a provisioned release build.
public struct KeychainSecureStore: SecureValueStore, Sendable {
    public let service: String

    public init(service: String = "com.ghostmedia.output-server") {
        self.service = service
    }

    public func data(for key: String) throws -> Data? {
        var query = baseQuery(for: key)
        query[kSecReturnData as String] = true
        query[kSecMatchLimit as String] = kSecMatchLimitOne

        var result: CFTypeRef?
        let status = SecItemCopyMatching(query as CFDictionary, &result)
        if status == errSecItemNotFound {
            return nil
        }
        guard status == errSecSuccess, let data = result as? Data else {
            throw SecureStoreError.keychainStatus(status)
        }
        return data
    }

    public func set(_ data: Data, for key: String) throws {
        let query = baseQuery(for: key)
        let attributes: [String: Any] = [kSecValueData as String: data]
        let updateStatus = SecItemUpdate(query as CFDictionary, attributes as CFDictionary)
        if updateStatus == errSecSuccess {
            return
        }
        guard updateStatus == errSecItemNotFound else {
            throw SecureStoreError.keychainStatus(updateStatus)
        }

        var addition = query
        attributes.forEach { addition[$0.key] = $0.value }
        let addStatus = SecItemAdd(addition as CFDictionary, nil)
        guard addStatus == errSecSuccess else {
            throw SecureStoreError.keychainStatus(addStatus)
        }
    }

    private func baseQuery(for key: String) -> [String: Any] {
        [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: key,
        ]
    }
}
