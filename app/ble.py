from bleak import BleakClient, BleakScanner

from .protocol import AUDIO, CONTROL, EVENT, INFO, RX_AUDIO, SERVICE, payload_limit


async def scan(seconds=5):
    found = await BleakScanner.discover(timeout=seconds, return_adv=True, service_uuids=[SERVICE])
    return {dev.address: (dev, adv.local_name or dev.name or "LuckyLink")
            for dev, adv in found.values() if SERVICE in (adv.service_uuids or [])}


class BleTransport:
    def __init__(self, device, disconnected):
        self.client = BleakClient(device, disconnected_callback=lambda _: disconnected.set(),
                                  pair=True, timeout=30, services=[SERVICE])
        self.write_limit = 236
        self.mtu = None
        self.on_phase = None

    async def info(self, version):
        import json
        from .protocol import validate_info
        if self.on_phase:
            self.on_phase("连接中")
        await self.client.connect()
        data = await self.client.read_gatt_char(INFO, use_cached=False)
        info = json.loads(data.decode("utf-8"))
        validate_info(info, version)
        self.mtu = self.client.mtu_size
        if version == 2:
            char = self.client.services.get_characteristic(RX_AUDIO)
            if char is None:
                raise ValueError("设备缺少 RX_AUDIO 特征，请检查固件版本")
            self.write_limit = min(payload_limit(self.mtu), (char.max_write_without_response_size - 8) // 2 * 2)
            if self.write_limit < 2:
                raise ValueError("设备 RX_AUDIO 写入长度不足")
        return info

    async def subscribe(self, on_event, on_audio):
        await self.client.start_notify(EVENT, lambda _, data: on_event(bytes(data)))
        await self.client.start_notify(AUDIO, lambda _, data: on_audio(bytes(data)))

    async def write_control(self, data):
        await self.client.write_gatt_char(CONTROL, data, response=True)

    async def write_audio(self, data):
        await self.client.write_gatt_char(RX_AUDIO, data, response=False)
