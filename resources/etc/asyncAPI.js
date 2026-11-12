try {
    var ch = new QWebChannel(qt.webChannelTransport, function (channel) {
        // Preserve the historical channel and widget globals.
        window.channel = channel.objects;

        if (channel.objects.widget) {
            window.widget = channel.objects.widget;
        }

        if (channel.objects.sankore) {
            window.sankore = channel.objects.sankore;
            window.sankore.async = {};
            window.sankore.async.preference = function (key, def) {
                return new Promise(function (resolve) {
                    window.sankore.preference(key, def, resolve);
                });
            };
            window.sankore.async.preferenceKeys = function () {
                return new Promise(function (resolve) {
                    window.sankore.preferenceKeys(resolve);
                });
            };
        }

        if (window.__openboardIntegration) {
            try {
                window.__openboardIntegration.connect(channel.objects.openboardBridge);
            } catch (error) {
                window.__openboardIntegration.fail();
            }
        }
    });
} catch (error) {
    if (window.__openboardIntegration) {
        window.__openboardIntegration.fail();
    } else {
        throw error;
    }
}
