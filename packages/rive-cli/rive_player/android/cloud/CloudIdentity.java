package app.rive.player;

import android.content.Context;
import android.content.SharedPreferences;
import android.security.keystore.KeyGenParameterSpec;
import android.security.keystore.KeyProperties;
import android.util.Base64;
import android.util.Log;
import java.io.IOException;
import java.math.BigInteger;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.security.GeneralSecurityException;
import java.security.KeyPairGenerator;
import java.security.KeyStore;
import java.security.Signature;
import java.security.SignatureException;
import java.security.interfaces.ECPublicKey;
import java.security.spec.ECGenParameterSpec;
import java.security.spec.ECPoint;
import java.util.UUID;

// The host supplies the engine and namespace together. A different game
// installed over the same player package must never inherit this key.
public final class CloudIdentity {
    private static final String STORE = "AndroidKeyStore";
    private final String installId;
    private final String alias;

    public CloudIdentity(Context context, String namespaceKey) {
        SharedPreferences prefs = context.getSharedPreferences("rive_cloud", Context.MODE_PRIVATE);
        String scope = base64url(namespaceKey.getBytes(StandardCharsets.UTF_8));
        String id = prefs.getString(scope, null);
        if (id == null) {
            id = UUID.randomUUID().toString();
            prefs.edit().putString(scope, id).apply();
        }

        installId = id;
        // A failed preference write can lose the installation label. It
        // must never lose the key that owns this player's saves.
        alias = "rive.cloud.device." + scope;
    }

    public String installId() {
        return installId;
    }

    // scriptnet supplies the complete hello message, including its version prefix.
    public synchronized String[] signHello(byte[] message) {
        try {
            KeyStore.PrivateKeyEntry key = deviceKey();
            Signature signer = Signature.getInstance("SHA256withECDSA");
            signer.initSign(key.getPrivateKey());
            signer.update(message);

            ECPublicKey pub = (ECPublicKey) key.getCertificate().getPublicKey();
            ECPoint point = pub.getW();
            String jwk = "{\"kty\":\"EC\",\"crv\":\"P-256\",\"x\":\""
                    + base64url(unsigned32(point.getAffineX())) + "\",\"y\":\""
                    + base64url(unsigned32(point.getAffineY())) + "\"}";

            return new String[] {jwk, base64url(rawSignature(signer.sign()))};
        } catch (GeneralSecurityException | IOException | RuntimeException e) {
            Log.w("RiveCloud", "Could not sign hello", e);
            return null;
        }
    }

    // Sign-out changes the player key but keeps the installation label.
    public synchronized void forgetDevice() {
        try {
            store().deleteEntry(alias);
        } catch (GeneralSecurityException | IOException | RuntimeException e) {
            Log.w("RiveCloud", "Could not remove the player key", e);
        }
    }

    private KeyStore.PrivateKeyEntry deviceKey() throws GeneralSecurityException, IOException {
        KeyStore store = store();
        if (!store.containsAlias(alias)) {
            KeyPairGenerator generator = KeyPairGenerator.getInstance(
                    KeyProperties.KEY_ALGORITHM_EC, STORE);
            generator.initialize(new KeyGenParameterSpec.Builder(alias,
                    KeyProperties.PURPOSE_SIGN | KeyProperties.PURPOSE_VERIFY)
                    .setAlgorithmParameterSpec(new ECGenParameterSpec("secp256r1"))
                    .setDigests(KeyProperties.DIGEST_SHA256)
                    .build());
            generator.generateKeyPair();
        }

        return (KeyStore.PrivateKeyEntry) store.getEntry(alias, null);
    }

    private static KeyStore store() throws GeneralSecurityException, IOException {
        KeyStore store = KeyStore.getInstance(STORE);
        store.load(null);
        return store;
    }

    private static String base64url(byte[] bytes) {
        return Base64.encodeToString(bytes, Base64.URL_SAFE | Base64.NO_PADDING | Base64.NO_WRAP);
    }

    // Android Keystore returns DER. Rive Cloud expects fixed-width r || s.
    // All DER lengths for a P-256 signature fit in one byte.
    static byte[] rawSignature(byte[] der) throws SignatureException {
        ByteBuffer in = ByteBuffer.wrap(der);
        if (der.length < 8 || der.length > 72 || in.get() != 0x30 || in.get() != in.remaining()) {
            throw new SignatureException("Invalid P-256 signature");
        }

        ByteBuffer raw = ByteBuffer.allocate(64);
        for (int i = 0; i < 2; i++) {
            if (in.remaining() < 3 || in.get() != 2) {
                throw new SignatureException("Expected an integer");
            }

            int size = in.get();
            if (size < 1 || size > 33 || size > in.remaining()) {
                throw new SignatureException("Invalid P-256 integer length");
            }

            byte[] scalar = new byte[size];
            in.get(scalar);
            raw.put(unsigned32(new BigInteger(scalar)));
        }
        if (in.hasRemaining()) {
            throw new SignatureException("Trailing signature data");
        }

        return raw.array();
    }

    private static byte[] unsigned32(BigInteger n) throws SignatureException {
        if (n.signum() < 0 || n.bitLength() > 256) {
            throw new SignatureException("Invalid P-256 integer");
        }

        byte[] bytes = n.toByteArray();
        int size = Math.min(32, bytes.length);
        byte[] raw = new byte[32];
        System.arraycopy(bytes, bytes.length - size, raw, raw.length - size, size);
        return raw;
    }
}
