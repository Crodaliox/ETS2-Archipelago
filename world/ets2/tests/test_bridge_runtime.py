import asyncio
import json
import unittest

from ets2_archipelago_client.bridge import LocalBridge
from ets2_archipelago_client.config import BRIDGE_PROTOCOL_VERSION


class FakeContext:
    game = "Euro Truck Simulator 2"
    is_archipelago_connected = True
    session_id = "test-session"

    def __init__(self):
        self.exit_event = asyncio.Event()
        self.received_location = None

    async def queue_location_check(self, message):
        self.received_location = message
        return True, 12345

    async def mark_goal_complete(self):
        self.goal_complete = True


class BridgeRuntimeTests(unittest.IsolatedAsyncioTestCase):
    async def test_handshake_location_ack_and_item_ack(self):
        context = FakeContext()
        bridge = LocalBridge(context, host="127.0.0.1", port=0)
        await bridge.start()
        port = bridge.server.sockets[0].getsockname()[1]
        reader, writer = await asyncio.open_connection("127.0.0.1", port)

        try:
            writer.write((json.dumps({"type": "hello", "protocol": BRIDGE_PROTOCOL_VERSION}) + "\n").encode())
            await writer.drain()
            welcome = json.loads((await reader.readline()).decode())
            self.assertEqual(welcome["type"], "welcome")

            writer.write((json.dumps({"type": "location_check", "event_id": "evt-1", "location_name": "Delivery 1"}) + "\n").encode())
            await writer.drain()
            location_ack = json.loads((await reader.readline()).decode())
            self.assertTrue(location_ack["accepted"])
            self.assertEqual(location_ack["location_id"], 12345)

            item_payload = {
                "type": "received_item",
                "session_id": "test-session",
                "index": 7,
                "item_id": 987,
            }
            delivery = asyncio.create_task(bridge.send_item_and_wait(item_payload))
            received_item = json.loads((await reader.readline()).decode())
            self.assertEqual(received_item["index"], 7)

            writer.write((json.dumps({
                "type": "item_ack",
                "session_id": "test-session",
                "index": 7,
                "applied": True,
            }) + "\n").encode())
            await writer.drain()
            await asyncio.wait_for(delivery, timeout=2)
        finally:
            context.exit_event.set()
            writer.close()
            await writer.wait_closed()
            await bridge.stop()


if __name__ == "__main__":
    unittest.main()
