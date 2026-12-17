package app.rive.evi;

import android.app.Activity;
import android.app.Service;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.content.pm.PackageManager;
import android.os.Binder;
import android.os.Build;
import android.os.IBinder;
import android.os.Parcel;
import android.os.ParcelFileDescriptor;
import android.os.RemoteException;
import java.util.HashMap;
import java.util.concurrent.Executor;
import java.util.concurrent.Executors;

// A sandboxed process of the app's own, running the app's native code on a
// socket the app hands it. An app that starts them declares this service in
// its manifest with android:process and android:isolatedProcess="true".
public class ProcessService extends Service {
    // The app may be waiting for a process on its main thread, so its
    // connection arrives on another.
    private static final Executor connections = Executors.newSingleThreadExecutor();
    private static final HashMap<Long, ServiceConnection> bindings = new HashMap<>();
    private static long lastBinding;

    @Override
    public IBinder onBind(Intent intent) {
        return new Binder() {
            @Override
            protected boolean onTransact(int code, Parcel data, Parcel reply, int flags)
                    throws RemoteException {
                if (code != FIRST_CALL_TRANSACTION) {
                    return super.onTransact(code, data, reply, flags);
                }
                String library = data.readString();
                String role = data.readString();
                int socket = data.readFileDescriptor().detachFd();
                new Thread(() -> {
                    System.loadLibrary(library);
                    run(socket, role);
                    // The process has the one job.
                    System.exit(0);
                }).start();
                return true;
            }
        };
    }

    // From the app's process: starts a process of its own for role and hands
    // it one end of a socket. Returns what stop takes, or 0. Bound from the
    // application, so it outlives an activity Android makes anew.
    static long start(Activity activity, String role, boolean important, int socket) {
        ParcelFileDescriptor descriptor = ParcelFileDescriptor.adoptFd(socket);
        try {
            // Before Android 10 a service runs once however it is asked for.
            if (Build.VERSION.SDK_INT < 29) {
                descriptor.close();
                return 0;
            }
            String library = activity.getPackageManager()
                    .getActivityInfo(activity.getComponentName(), PackageManager.GET_META_DATA)
                    .metaData.getString("android.app.lib_name");
            long binding;
            synchronized (bindings) {
                binding = ++lastBinding;
            }
            ServiceConnection connection = new ServiceConnection() {
                @Override
                public void onServiceConnected(ComponentName name, IBinder binder) {
                    Parcel data = Parcel.obtain();
                    try {
                        data.writeString(library);
                        data.writeString(role);
                        data.writeFileDescriptor(descriptor.getFileDescriptor());
                        binder.transact(
                                IBinder.FIRST_CALL_TRANSACTION, data, null, IBinder.FLAG_ONEWAY);
                    } catch (Exception e) {
                        // The process died first; the app's end of the socket says so.
                    } finally {
                        data.recycle();
                        close(descriptor);
                    }
                }

                @Override
                public void onServiceDisconnected(ComponentName name) {}
            };
            Context application = activity.getApplicationContext();
            int flags = Context.BIND_AUTO_CREATE | (important ? Context.BIND_IMPORTANT : 0);
            if (!application.bindIsolatedService(
                    new Intent(application, ProcessService.class), flags,
                    role + "_" + binding, connections, connection)) {
                descriptor.close();
                return 0;
            }
            synchronized (bindings) {
                bindings.put(binding, connection);
            }
            return binding;
        } catch (Exception e) {
            close(descriptor);
            return 0;
        }
    }

    private static void close(ParcelFileDescriptor descriptor) {
        try {
            descriptor.close();
        } catch (Exception e) {
            // Nothing holds it then.
        }
    }

    static void stop(Activity activity, long binding) {
        ServiceConnection connection;
        synchronized (bindings) {
            connection = bindings.remove(binding);
        }
        if (connection != null) {
            activity.getApplicationContext().unbindService(connection);
        }
    }

    private static native void run(int socket, String role);
}
