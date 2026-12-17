try {
    new QWebChannel(qt.webChannelTransport, function (channel) {
        if (channel && channel.objects && channel.objects.testHost) {
            window.__openboardTestHost = channel.objects.testHost;
        }

        if (window.__openboardIntegration) {
            try {
                window.__openboardIntegration.connect(channel && channel.objects ? channel.objects.openboardBridge : null);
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
