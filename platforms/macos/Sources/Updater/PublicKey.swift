// Sparkle's generate_keys exports a base64-encoded 32-byte Ed25519 seed.
import CryptoKit
import Foundation

guard let encoded = readLine(), let seed = Data(base64Encoded: encoded), seed.count == 32 else {
  fatalError("Expected a Sparkle Ed25519 signing seed")
}
let key = try Curve25519.Signing.PrivateKey(rawRepresentation: seed)
print(key.publicKey.rawRepresentation.base64EncodedString())
