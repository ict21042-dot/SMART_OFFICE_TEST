import paho.mqtt.client as mqtt
import json
import time
import os

# MQTT Configuration
MQTT_BROKER = os.environ.get('MQTT_BROKER', '47.236.59.210')
MQTT_PORT = int(os.environ.get('MQTT_PORT', '1883'))
MQTT_USER = os.environ.get('MQTT_USER', 'rnr_iot_user')
MQTT_PASS = os.environ.get('MQTT_PASS', 'rnr_iot_2025!')

# Node IDs from your setup
NODE_ID1 = os.environ.get('MQTT_NODE_ID', 'BCFF4DCFEA9F')
NODE_ID2 = os.environ.get('MQTT_NODE_ID2', '44179311A53A')

TOPIC1 = f'devices/{NODE_ID1}/commands'
TOPIC2 = f'devices/{NODE_ID2}/commands'

def on_connect(client, userdata, flags, rc, properties=None):
    if rc == 0:
        print("Connected to MQTT Broker!")
    else:
        print(f"Failed to connect, return code {rc}")

def publish_relay_command(node_id, topic, relay_num, state):
    payload = json.dumps({
        "action": "RELAY_CONTROL",
        "relay": relay_num,
        "state": state
    })
    client.publish(topic, payload)
    print(f"Published to {node_id} ({topic}): {payload}")

# Create MQTT client
client = mqtt.Client(callback_api_version=mqtt.CallbackAPIVersion.VERSION2)
client.username_pw_set(MQTT_USER, MQTT_PASS)
client.on_connect = on_connect

# Connect to broker
print(f"Connecting to {MQTT_BROKER}:{MQTT_PORT}")
client.connect(MQTT_BROKER, MQTT_PORT, 60)
client.loop_start()

# Wait for connection
time.sleep(2)

print("\n=== Testing Relay Control ===")
print("Note: Arduino code currently blocks ON commands (forces OFF)")
print("This test will send ON commands, but relays may stay OFF")

# Test sequence
try:
    # Test Node 1 - Relay 3 ON
    print(f"\nTesting Node 1 ({NODE_ID1}) - Relay 3 ON")
    publish_relay_command(NODE_ID1, TOPIC1, 3, True)
    time.sleep(2)

    # Test Node 1 - Relay 3 OFF
    print(f"Testing Node 1 ({NODE_ID1}) - Relay 3 OFF")
    publish_relay_command(NODE_ID1, TOPIC1, 3, False)
    time.sleep(2)

    # Test Node 2 - Relay 3 ON
    print(f"\nTesting Node 2 ({NODE_ID2}) - Relay 3 ON")
    publish_relay_command(NODE_ID2, TOPIC2, 3, True)
    time.sleep(2)

    # Test Node 2 - Relay 3 OFF
    print(f"Testing Node 2 ({NODE_ID2}) - Relay 3 OFF")
    publish_relay_command(NODE_ID2, TOPIC2, 3, False)
    time.sleep(2)

    # Test other relays
    print(f"\nTesting Node 1 - Relay 1 (Light) ON")
    publish_relay_command(NODE_ID1, TOPIC1, 1, True)
    time.sleep(2)

    print(f"Testing Node 1 - Relay 2 (Fan) ON")
    publish_relay_command(NODE_ID1, TOPIC1, 2, True)
    time.sleep(2)

    print(f"Testing Node 2 - Relay 1 (Light) ON")
    publish_relay_command(NODE_ID2, TOPIC2, 1, True)
    time.sleep(2)

    print(f"Testing Node 2 - Relay 2 (Fan) ON")
    publish_relay_command(NODE_ID2, TOPIC2, 2, True)
    time.sleep(2)

    print("\n=== Test Complete ===")
    print("Check Arduino serial output for received commands")
    print("Note: Due to blocking code, relays should remain OFF")

except KeyboardInterrupt:
    print("\nTest interrupted")

finally:
    client.loop_stop()
    client.disconnect()
    print("Disconnected from MQTT Broker")