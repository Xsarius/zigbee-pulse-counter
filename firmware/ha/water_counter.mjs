/*
 * Zigbee2MQTT external converter - water / heat pulse counter (firmware v0.5+)
 *
 * Install: copy this file to <z2m data>/external_converters/water_counter.mjs and
 * restart Zigbee2MQTT (or upload it in the frontend: Settings -> Dev console -> External converters).
 *
 * Device: model "water-counter", manufacturer "SDKJ Kuba Jaloszynski" (before v1.0: "DIY").
 *   EP 1 = input IN1 (J1 pin 1), EP 2 = input IN2 (J1 pin 3)
 *   Each endpoint: Metering (0x0702) + Counter config (0xFC10, no manufacturer code)
 *
 * Exposes per input, depending on its configured role:
 *   water_hot / water_cold -> water_consumed_in1|in2 (m3, HA device_class water, total_increasing)
 *                             flow_in1|in2 (L/min, average over the last pulse, firmware v1.0+)
 *   heat                   -> energy_in1|in2        (kWh, HA device_class energy, total_increasing)
 *                             power_in1|in2 (W, firmware v1.0+)
 *   generic                -> pulses_in1|in2        (raw count)
 *   disabled               -> nothing
 * plus config entities: role, pulse_value, meter_reading, release_ms (and pulse_count),
 * and battery (%, voltage, battery_low) from EP 1.
 *
 * After changing a role, press "Reconfigure" on the device page (or restart Z2M)
 * so Home Assistant gets the new entities.
 */
import {Zcl} from "zigbee-herdsman";
import * as exposes from "zigbee-herdsman-converters/lib/exposes";
import * as m from "zigbee-herdsman-converters/lib/modernExtend";
import * as reporting from "zigbee-herdsman-converters/lib/reporting";

const e = exposes.presets;
const ea = exposes.access;

const ENDPOINTS = {in1: 1, in2: 2};
const ROLES = {0: "disabled", 1: "water_hot", 2: "water_cold", 3: "heat", 4: "generic"};
const ROLE_IDS = Object.fromEntries(Object.entries(ROLES).map(([k, v]) => [v, Number(k)]));
const DEFAULT_ROLE = {1: "water_hot", 2: "water_cold"};

const CONFIG_CLUSTER = "wcConfig";

/* --------------------------------------------------------------- helpers */

const epName = (id) => (id === 1 ? "in1" : "in2");

const roleOf = (device, epId) => {
    // zhc also calls exposes with a placeholder device, and herdsman throws while the
    // custom cluster is not registered yet: fall back to the default role in both cases
    let v;
    try {
        v = device?.getEndpoint?.(epId)?.getClusterAttributeValue?.(CONFIG_CLUSTER, "role");
    } catch {
        v = undefined;
    }
    return v !== undefined && ROLES[v] !== undefined ? ROLES[v] : DEFAULT_ROLE[epId];
};

const family = (role) => (role === "water_hot" || role === "water_cold" ? "water" : role === "heat" ? "heat" : role === "generic" ? "count" : "none");

// base units per display unit: water L -> m3, heat Wh -> kWh, count 1
const SCALE = {water: 1000, heat: 1000, count: 1, none: 1};
const UNIT = {water: "m³", heat: "kWh", count: undefined, none: undefined};
const BASE_UNIT = {water: "L", heat: "Wh", count: "pulses", none: ""};

// uint48 may arrive as number, bigint or [high, low] depending on the herdsman version
const u48 = (v) => {
    if (Array.isArray(v)) return v[0] * 2 ** 32 + v[1];
    if (typeof v === "bigint") return Number(v);
    return Number(v);
};

const round = (v, digits) => Math.round(v * 10 ** digits) / 10 ** digits;

/* --------------------------------------------------------------- fromZigbee */

const fzMetering = {
    cluster: "seMetering",
    type: ["attributeReport", "readResponse"],
    convert: (model, msg, publish, options, meta) => {
        const ep = epName(msg.endpoint.ID);
        const fam = family(roleOf(meta.device, msg.endpoint.ID));
        const result = {};
        if (msg.data.currentSummDelivered !== undefined) {
            const raw = u48(msg.data.currentSummDelivered);
            if (fam === "water") result[`water_consumed_${ep}`] = round(raw / SCALE.water, 3);
            if (fam === "heat") result[`energy_${ep}`] = round(raw / SCALE.heat, 3);
            if (fam === "count") result[`pulses_${ep}`] = raw;
        }
        // v1.0: InstantaneousDemand = base units per hour from the time between pulses (L/h, W)
        if (msg.data.instantaneousDemand !== undefined) {
            const perHour = Math.max(0, Number(msg.data.instantaneousDemand));
            if (fam === "water") result[`flow_${ep}`] = round(perHour / 60, 2);
            if (fam === "heat") result[`power_${ep}`] = perHour;
        }
        return result;
    },
};

const fzConfig = {
    cluster: CONFIG_CLUSTER,
    type: ["attributeReport", "readResponse"],
    convert: (model, msg, publish, options, meta) => {
        const ep = epName(msg.endpoint.ID);
        const d = msg.data;
        const result = {};
        // role first: the other values are interpreted with it
        if (d.role !== undefined) result[`role_${ep}`] = ROLES[d.role] ?? `unknown(${d.role})`;
        const fam = family(d.role !== undefined ? ROLES[d.role] : roleOf(meta.device, msg.endpoint.ID));
        if (d.pulseValue !== undefined) result[`pulse_value_${ep}`] = d.pulseValue;
        if (d.meterReading !== undefined) result[`meter_reading_${ep}`] = round(u48(d.meterReading) / SCALE[fam], 3);
        if (d.releaseMs !== undefined) result[`release_ms_${ep}`] = d.releaseMs;
        if (d.pulseCount !== undefined) result[`pulse_count_${ep}`] = d.pulseCount;
        return result;
    },
};

/* --------------------------------------------------------------- toZigbee */

const CONFIG_ATTRS = ["role", "pulseValue", "meterReading", "releaseMs", "pulseCount"];

const refresh = async (endpoint) => {
    await endpoint.read(CONFIG_CLUSTER, CONFIG_ATTRS);
    await endpoint.read("seMetering", ["currentSummDelivered"]);
};

const tzConfig = {
    key: ["role", "pulse_value", "meter_reading", "release_ms", "pulse_count"],
    convertSet: async (entity, key, value, meta) => {
        const ep = meta.endpoint_name ?? "in1";
        const role = roleOf(meta.device, ENDPOINTS[ep]);
        switch (key) {
            case "role": {
                if (ROLE_IDS[value] === undefined) throw new Error(`role must be one of ${Object.values(ROLES).join(", ")}`);
                await entity.write(CONFIG_CLUSTER, {role: ROLE_IDS[value]});
                break;
            }
            case "pulse_value": {
                const v = Math.round(Number(value));
                if (!(v >= 1 && v <= 1000000)) throw new Error("pulse_value must be 1..1000000 (L, Wh or count per pulse)");
                await entity.write(CONFIG_CLUSTER, {pulseValue: v});
                break;
            }
            case "meter_reading": {
                const base = Math.round(Number(value) * SCALE[family(role)]);
                if (!(base >= 0 && base <= 0xffffffffffff)) throw new Error("meter_reading out of range");
                await entity.write(CONFIG_CLUSTER, {meterReading: base});
                break;
            }
            case "release_ms": {
                const v = Math.round(Number(value));
                if (!(v >= 10 && v <= 10000)) throw new Error("release_ms must be 10..10000");
                await entity.write(CONFIG_CLUSTER, {releaseMs: v});
                break;
            }
            default:
                throw new Error(`${key} is read-only`);
        }
        // read back: the device may adjust related values (e.g. role change resets the pulse value)
        await refresh(entity);
    },
    convertGet: async (entity, key, meta) => {
        await refresh(entity);
    },
};

/* --------------------------------------------------------------- exposes */

const exposesFn = (device, options) => {
    const list = [];
    for (const [name, id] of Object.entries(ENDPOINTS)) {
        const role = roleOf(device, id);
        const fam = family(role);
        const label = {water_hot: "Hot water", water_cold: "Cold water", heat: "Heat energy", generic: "Pulses"}[role];

        if (fam === "water") {
            list.push(e.numeric("water_consumed", ea.STATE_GET).withEndpoint(name).withUnit("m³").withLabel(label)
                .withDescription(`Total ${role === "water_hot" ? "hot" : "cold"} water (input ${name})`));
            list.push(e.numeric("flow", ea.STATE).withEndpoint(name).withUnit("L/min").withLabel(`${label} flow`)
                .withDescription(`Average flow over the last pulse (input ${name}); 0 when no pulse is due`));
        } else if (fam === "heat") {
            list.push(e.numeric("energy", ea.STATE_GET).withEndpoint(name).withUnit("kWh").withLabel(label)
                .withDescription(`Total heat energy (input ${name})`));
            list.push(e.numeric("power", ea.STATE).withEndpoint(name).withUnit("W").withLabel(`${label} power`)
                .withDescription(`Average heat power over the last pulse (input ${name})`));
        } else if (fam === "count") {
            list.push(e.numeric("pulses", ea.STATE_GET).withEndpoint(name).withLabel(label)
                .withDescription(`Total pulses x pulse value (input ${name})`));
        }

        list.push(e.enum("role", ea.ALL, Object.values(ROLES)).withEndpoint(name).withCategory("config")
            .withDescription(`What is connected to input ${name}. After changing it, press Reconfigure to refresh entities.`));
        if (fam !== "none") {
            list.push(e.numeric("pulse_value", ea.ALL).withEndpoint(name).withCategory("config").withUnit(BASE_UNIT[fam])
                .withValueMin(1).withValueMax(1000000)
                .withDescription(`Value of one pulse in ${BASE_UNIT[fam]} (water meters: 10 L)`));
            list.push(e.numeric("meter_reading", ea.ALL).withEndpoint(name).withCategory("config")
                .withValueMin(0).withValueMax(999999999)
                .withDescription(`Set to the number shown on the physical meter${UNIT[fam] ? ` (${UNIT[fam]})` : ""}`));
            list.push(e.numeric("release_ms", ea.ALL).withEndpoint(name).withCategory("config").withUnit("ms")
                .withValueMin(10).withValueMax(10000)
                .withDescription("Debounce: input must stay open this long before the next pulse can count"));
            list.push(e.numeric("pulse_count", ea.STATE_GET).withEndpoint(name).withCategory("diagnostic")
                .withDescription("Raw pulses counted since the last reset"));
        }
    }
    return list;
};

/* --------------------------------------------------------------- configure */

const configureMetering = async (device, coordinatorEndpoint) => {
    for (const id of Object.values(ENDPOINTS)) {
        const endpoint = device.getEndpoint(id);
        await reporting.bind(endpoint, coordinatorEndpoint, ["seMetering"]);
        await endpoint.configureReporting("seMetering", [
            {attribute: "currentSummDelivered", minimumReportInterval: 30, maximumReportInterval: 3600, reportableChange: 1},
            {attribute: "instantaneousDemand", minimumReportInterval: 5, maximumReportInterval: 3600, reportableChange: 1},
        ]);
        await refresh(endpoint);
    }
};

/* --------------------------------------------------------------- definition */

export default {
    zigbeeModel: ["water-counter"],
    model: "water-counter",
    vendor: "SDKJ Kuba Jaloszynski",
    description: "Battery pulse counter for water / heat meters (nRF52840, 2 inputs)",
    // updates come from a local index, see make_ota_index.py
    ota: true,
    extend: [
        m.deviceAddCustomCluster(CONFIG_CLUSTER, {
            name: CONFIG_CLUSTER,
            ID: 0xfc10,
            attributes: {
                role: {name: "role", ID: 0x0000, type: Zcl.DataType.ENUM8, write: true},
                pulseValue: {name: "pulseValue", ID: 0x0001, type: Zcl.DataType.UINT32, write: true},
                meterReading: {name: "meterReading", ID: 0x0002, type: Zcl.DataType.UINT48, write: true},
                releaseMs: {name: "releaseMs", ID: 0x0003, type: Zcl.DataType.UINT16, write: true},
                pulseCount: {name: "pulseCount", ID: 0x0004, type: Zcl.DataType.UINT32},
            },
            commands: {},
            commandsResponse: {},
        }),
        // must come after deviceAddCustomCluster: configure steps run in this order,
        // and a definition-level configure would run before all of them
        {configure: [configureMetering], isModernExtend: true},
        m.deviceEndpoints({endpoints: ENDPOINTS}),
        m.identify(),
        // v0.5: Power Configuration on EP 1. Firmware reports percentage (CR2450 curve),
        // voltage (100 mV) and BatteryAlarmState bit 0 below 2.4 V.
        m.battery({
            percentage: true,
            voltage: true,
            lowStatus: true,
            percentageReportingConfig: {min: "1_HOUR", max: "MAX", change: 2},
            voltageReporting: true,
            voltageReportingConfig: {min: "1_HOUR", max: "MAX", change: 1},
            lowStatusReportingConfig: {min: "1_HOUR", max: "MAX", change: 1},
        }),
    ],
    fromZigbee: [fzMetering, fzConfig],
    toZigbee: [tzConfig],
    exposes: exposesFn,
};
