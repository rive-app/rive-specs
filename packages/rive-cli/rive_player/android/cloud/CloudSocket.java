package app.rive.player;

import java.util.concurrent.TimeUnit;
import okhttp3.HttpUrl;
import okhttp3.OkHttpClient;
import okhttp3.Request;
import okhttp3.Response;
import okhttp3.WebSocket;
import okhttp3.WebSocketListener;
import okio.ByteString;

// Each connection is a room. OkHttp delivers whole frames on its own threads.
final class CloudSocket extends WebSocketListener {
    private static final OkHttpClient client = new OkHttpClient.Builder()
            .followRedirects(false)
            .pingInterval(15, TimeUnit.SECONDS)
            .build();

    private final long id;
    private final int maxBytes;
    private final WebSocket socket;

    CloudSocket(long id, String url, int maxBytes) {
        this.id = id;
        this.maxBytes = maxBytes;

        // scriptnet checked the origin. Require OkHttp to parse the same
        // secure authority before it sends the room's credentials.
        Request request = new Request.Builder().url(url).build();
        HttpUrl address = request.url();
        String origin = "wss://" + address.host();
        if (!address.isHttps() || address.port() != 443
                || !(url.startsWith(origin + "/") || url.startsWith(origin + ":443/"))) {
            throw new IllegalArgumentException("Invalid room address");
        }

        socket = client.newWebSocket(request, this);
    }

    boolean send(byte[] bytes) {
        return socket.send(ByteString.of(bytes));
    }

    long buffered() {
        return socket.queueSize();
    }

    void close(int code) {
        // OkHttp writes the queued messages before the close frame.
        socket.close(code, null);
    }

    @Override
    public void onOpen(WebSocket socket, Response response) {
        opened(id);
    }

    @Override
    public void onMessage(WebSocket socket, ByteString data) {
        if (data.size() > maxBytes || !received(id, data.toByteArray())) {
            closed(id, 1009);
            socket.close(1009, null);
        }
    }

    @Override
    public void onMessage(WebSocket socket, String text) {
        // Rooms speak a binary protocol.
        closed(id, 1003);
        socket.close(1003, null);
    }

    @Override
    public void onClosing(WebSocket socket, int code, String reason) {
        closed(id, code);
        socket.close(1000, null);
    }

    @Override
    public void onFailure(WebSocket socket, Throwable error, Response response) {
        closed(id, 1006);
    }

    private static native void opened(long id);
    private static native boolean received(long id, byte[] data);
    private static native void closed(long id, int code);
}
