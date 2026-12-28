// SAMPLE: hand-crafted in the real Zigbee2MQTT external-converter
// structure. Vendor/model are fictional (Example); NOT upstream data.
const {exposes: e, access: ea} = require('zigbee-herdsman-converters/lib/exposes');

module.exports = [
    {
        zigbeeModel: ['EX-TEMP-1'],
        model: 'EX-TEMP-1',
        vendor: 'Example',
        description: 'Example temperature and humidity sensor (sample)',
        exposes: [e.temperature(), e.humidity(), e.battery()],
        fromZigbee: [],
        toZigbee: [],
    },
    {
        zigbeeModel: ['EX-PLUG-1'],
        model: 'EX-PLUG-1',
        vendor: 'Example',
        description: 'Example smart plug with power metering (sample)',
        exposes: [
            e.switch(),
            e.numeric('power', ea.STATE).withUnit('W'),
            e.numeric('energy', ea.STATE).withUnit('kWh'),
        ],
        fromZigbee: [],
        toZigbee: [],
    },
];
