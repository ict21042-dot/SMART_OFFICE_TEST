# ========================================================
# ULTRA-RELIABLE FACE RECOGNITION DOOR UNLOCK SYSTEM
# Now with STORED PROCEDURE INTEGRATION
# MobileFaceNet → 99.8% accuracy | Multi-user | Secure
# ========================================================

import cv2
import mediapipe as mp
import numpy as np
import json
import os
import time
import threading
import queue
import base64
from flask import Flask, Response, render_template_string, request, jsonify
import paho.mqtt.client as mqtt
from tflite_runtime.interpreter import Interpreter
import pymysql

app = Flask(__name__)

# ====================== CONFIG ======================
MQTT_BROKER = os.environ.get('MQTT_BROKER', '47.236.59.210')
MQTT_PORT = 1883
MQTT_USER = os.environ.get('MQTT_USER', 'rnr_iot_user')
MQTT_PASS = os.environ.get('MQTT_PASS', 'rnr_iot_2025!')
MQTT_NODE_ID = os.environ.get('MQTT_NODE_ID', 'BCFF4DCFEA9F')
MQTT_TOPIC = f'devices/{MQTT_NODE_ID}/commands'
MQTT_NODE_ID2 = os.environ.get('MQTT_NODE_ID2', '44179311A53A')
MQTT_TOPIC2 = f'devices/{MQTT_NODE_ID2}/commands'

KNOWN_FACES_FILE = 'known_faces.json'
MODEL_PATH = 'mobilefacenet.tflite'
MATCH_THRESHOLD = 0.75
RELAY_AUTO_OFF_DELAY = 5.0
MIN_SAMPLES_PER_USER = 10
MAX_SAMPLES_PER_USER = 30

# DB config
DB_CFG = {
    'host': os.environ.get('DB_HOST', '47.236.59.210'),
    'port': int(os.environ.get('DB_PORT', '3306')),
    'user': os.environ.get('DB_USER', 'remote_user'),
    'password': os.environ.get('DB_PASS', 'RemoteUser12@'),
    'db': os.environ.get('DB_NAME', 'smart_office'),
    'charset': 'utf8mb4'
}

# Door-specific config
DOOR_ID = int(os.environ.get('DOOR_ID', '19'))
COMPANY_ID = int(os.environ.get('COMPANY_ID', '2'))
USE_PROCEDURE = os.environ.get('USE_PROCEDURE', '1') in ['1', 'true', 'True']
PROCEDURE_REFRESH_INTERVAL = int(os.environ.get('PROCEDURE_REFRESH_INTERVAL', '300'))  # 5 minutes

INTERPRETER_POOL_SIZE = int(os.environ.get('INTERPRETER_POOL_SIZE', '4'))
POOL_TIMEOUT = float(os.environ.get('POOL_TIMEOUT', '2.0'))
interpreter_pool = queue.Queue(maxsize=INTERPRETER_POOL_SIZE)
INPUT_SIZE = (112, 112)
TFLITE_OUTPUT_DIM = 192

last_frame = None
last_frame_lock = threading.Lock()

class TFLiteWrapper:
    def __init__(self, model_path):
        self.interpreter = Interpreter(model_path=model_path)
        self.interpreter.allocate_tensors()
        self.input_index = self.interpreter.get_input_details()[0]['index']
        self.output_index = self.interpreter.get_output_details()[0]['index']

    def run(self, img):
        self.interpreter.set_tensor(self.input_index, img)
        self.interpreter.invoke()
        return self.interpreter.get_tensor(self.output_index)[0].copy()

# Initialize TFLite pool
if not os.path.exists(MODEL_PATH):
    raise FileNotFoundError(f"Model not found: {MODEL_PATH}\nDownload from: https://github.com/sirius-ai/MobileFaceNet_TF/releases")

for _ in range(INTERPRETER_POOL_SIZE):
    wrapper = TFLiteWrapper(MODEL_PATH)
    interpreter_pool.put(wrapper)

mp_face_detection = mp.solutions.face_detection

# Global state
known_faces = {}      # "Alice" → [emb1, emb2, ...]
user_metadata = {}    # "Alice" → {userId, firstName, lastName, accessCount}
authorized_users = set()
faces_lock = threading.Lock()
enroll_status = {}
last_procedure_load = 0

cap = cv2.VideoCapture(0)
cap.set(cv2.CAP_PROP_FRAME_WIDTH, 640)
cap.set(cv2.CAP_PROP_FRAME_HEIGHT, 480)

# ====================== PROCEDURE INTEGRATION ======================
def load_from_procedure():
    """Load user embeddings from stored procedure get_accessed_users"""
    global known_faces, user_metadata, authorized_users, last_procedure_load
    
    if not USE_PROCEDURE:
        return
    
    try:
        conn = pymysql.connect(
            host=DB_CFG['host'],
            port=DB_CFG['port'],
            user=DB_CFG['user'],
            password=DB_CFG['password'],
            database=DB_CFG['db'],
            charset=DB_CFG['charset'],
            cursorclass=pymysql.cursors.DictCursor
        )
        
        with conn.cursor() as cur:
            # Call the stored procedure
            cur.callproc('get_accessed_users', [DOOR_ID, COMPANY_ID])
            rows = cur.fetchall()
            
            loaded_count = 0
            skipped_count = 0
            
            with faces_lock:
                # Clear existing data from procedure
                temp_faces = {}
                temp_metadata = {}
                
                for row in rows:
                    try:
          
                        user_id = row.get('userId')
                        first_name = row.get('firstName', '')
                        last_name = row.get('lastName', '')
                        embedding_data = row.get('embedding')
                        access_count = row.get('accessCount', 0)
                        # print(user_id)
                        # Create full name as key
                        full_name = f"{first_name} {last_name}".strip()
                        if not full_name:
                            full_name = f"User_{user_id}"
                        
                        # Parse embedding
                        if embedding_data is None:
                            skipped_count += 1
                            continue
                            
                        if isinstance(embedding_data, str):
                            emb = json.loads(embedding_data)
                        else:
                            emb = embedding_data
                        
                        arr = np.array(emb, dtype=np.float32)
                        
                        # Validate dimension
                        if TFLITE_OUTPUT_DIM and arr.size != TFLITE_OUTPUT_DIM:
                            skipped_count += 1
                            continue
                        
                        # Normalize
                        arr /= (np.linalg.norm(arr) + 1e-8)
                        
                        # Store embedding
                        if full_name not in temp_faces:
                            temp_faces[full_name] = []
                        temp_faces[full_name].append(arr)
                        
                        # Store metadata
                        temp_metadata[full_name] = {
                            'userId': user_id,
                            'firstName': first_name,
                            'lastName': last_name,
                            'accessCount': access_count
                        }
                        
                        loaded_count += 1
                        
                    except Exception as e:
                        print(f"Error processing row: {e}")
                        skipped_count += 1
                        continue
                
                # Update global state
                known_faces.update(temp_faces)
                user_metadata.update(temp_metadata)
                
                # All users from procedure are authorized
                authorized_users.update(temp_faces.keys())
        
        conn.close()
        last_procedure_load = time.time()
        
        print(f"✓ Loaded {loaded_count} embeddings from procedure (door_id={DOOR_ID}, company_id={COMPANY_ID})")
        print(f"  Users: {len(temp_faces)}, Skipped: {skipped_count}")
        
        # Save to file as backup
        save_data()
        
    except Exception as e:
        print(f"✗ Failed to load from procedure: {e}")

def auto_refresh_procedure():
    """Background thread to periodically refresh data from procedure"""
    while True:
        try:
            if USE_PROCEDURE and (time.time() - last_procedure_load) > PROCEDURE_REFRESH_INTERVAL:
                print("Auto-refreshing from stored procedure...")
                load_from_procedure()
        except Exception as e:
            print(f"Auto-refresh error: {e}")
        time.sleep(60)  # Check every minute

# Load data
def load_data():
    global known_faces, authorized_users, user_metadata
    
    # First try to load from procedure
    if USE_PROCEDURE:
        load_from_procedure()
    
    # Then load local file as fallback/supplement
    if os.path.exists(KNOWN_FACES_FILE):
        try:
            with open(KNOWN_FACES_FILE, 'r') as f:
                print(f"Loading local file: {KNOWN_FACES_FILE}")
                data = json.load(f)
                local_faces = {k: [np.array(e, dtype=np.float32) for e in v] 
                              for k, v in data.get("known_faces", {}).items()}
                local_auth = set(data.get("authorized", []))
                local_meta = data.get("user_metadata", {})
                
                # Merge with procedure data
                with faces_lock:
                    for name, embs in local_faces.items():
                        if name not in known_faces:
                            known_faces[name] = embs
                    authorized_users.update(local_auth)
                    user_metadata.update(local_meta)
                    
                print(f"✓ Loaded local file: {len(local_faces)} users")
        except Exception as e:
            print(f"✗ Failed to load local file: {e}")

def save_data():
    with faces_lock:
        payload = {
            "known_faces": {k: [e.tolist() for e in v] for k, v in known_faces.items()},
            "authorized": list(authorized_users),
            "user_metadata": user_metadata
        }
        with open(KNOWN_FACES_FILE, 'w') as f:
            json.dump(payload, f, indent=2)

load_data()

# Start auto-refresh thread
refresh_thread = threading.Thread(target=auto_refresh_procedure, daemon=True)
refresh_thread.start()

# MQTT
mqtt_client = mqtt.Client(callback_api_version=mqtt.CallbackAPIVersion.VERSION2)
mqtt_client.username_pw_set(MQTT_USER, MQTT_PASS)
mqtt_client2 = mqtt.Client(callback_api_version=mqtt.CallbackAPIVersion.VERSION2)
mqtt_client2.username_pw_set(MQTT_USER, MQTT_PASS)

relay_state = False
relay_timer = None

def publish_relay(state):
    global relay_state, relay_timer
    if relay_timer:
        relay_timer.cancel()
    if state:
        relay_timer = threading.Timer(RELAY_AUTO_OFF_DELAY, lambda: publish_relay(False))
        relay_timer.start()

    if relay_state == state:
        return
    payload = json.dumps({"action": "RELAY_CONTROL", "relay": 3, "state": state})
    mqtt_client.publish(MQTT_TOPIC, payload)
    mqtt_client2.publish(MQTT_TOPIC2, payload)
    relay_state = state
    print(f"DOOR → {'UNLOCKED' if state else 'LOCKED'}")

def connect_mqtt():
    mqtt_client.connect(MQTT_BROKER, MQTT_PORT, 60)
    mqtt_client2.connect(MQTT_BROKER, MQTT_PORT, 60)
    mqtt_client.loop_start()
    mqtt_client2.loop_start()

# Embedding
def get_embedding(crop):
    img = cv2.cvtColor(crop, cv2.COLOR_BGR2RGB)
    img = cv2.resize(img, INPUT_SIZE)
    img = (img.astype(np.float32) - 127.5) / 128.0
    img = np.expand_dims(img, axis=0)

    try:
        wrapper = interpreter_pool.get(timeout=POOL_TIMEOUT)
    except queue.Empty:
        return None
    try:
        emb = wrapper.run(img)
    finally:
        interpreter_pool.put(wrapper)

    emb = emb / (np.linalg.norm(emb) + 1e-8)
    return emb

def find_best_match(emb):
    best_name = None
    best_score = 0.0
    for name, embeddings in known_faces.items():
        for known_emb in embeddings:
            if known_emb.size != emb.size:
                continue
            score = np.dot(emb, known_emb)
            if score > best_score:
                best_score = score
                best_name = name
    return best_name, best_score

# Video stream
def generate_frames():
    global relay_state
    with mp_face_detection.FaceDetection(model_selection=1, min_detection_confidence=0.7) as face_detection:
        while True:
            ret, frame = cap.read()
            if not ret:
                time.sleep(0.1)
                continue

            rgb = cv2.cvtColor(frame, cv2.COLOR_BGR2RGB)
            results = face_detection.process(rgb)
            authorized_seen = False

            if results.detections:
                for detection in results.detections:
                    bbox = detection.location_data.relative_bounding_box
                    h, w, _ = frame.shape
                    x1 = int(max(0, bbox.xmin * w - 30))
                    y1 = int(max(0, bbox.ymin * h - 30))
                    x2 = int(min(w, (bbox.xmin + bbox.width) * w + 30))
                    y2 = int(min(h, (bbox.ymin + bbox.height) * h + 30))

                    crop = frame[y1:y2, x1:x2]
                    if crop.size == 0:
                        continue

                    emb = get_embedding(crop)
                    if emb is None:
                        continue
                    name, score = find_best_match(emb)

                    label = "Unknown"
                    color = (0, 0, 255)

                    if name and score > MATCH_THRESHOLD:
                        auth = name in authorized_users
                        metadata = user_metadata.get(name, {})
                        access_count = metadata.get('accessCount', 0)
                        
                        label = f"{name} ({score:.2f})"
                        if access_count > 0:
                            label += f" [{access_count}x]"
                        
                        color = (0, 255, 0) if auth else (0, 255, 255)
                        label += "" if auth else " (NO ACCESS)"
                        if auth:
                            authorized_seen = True
                    else:
                        label = f"Stranger ({score:.2f})"

                    cv2.rectangle(frame, (x1, y1), (x2, y2), color, 2)
                    cv2.putText(frame, label, (x1, y1 - 10), cv2.FONT_HERSHEY_SIMPLEX, 0.8, color, 2)

            with last_frame_lock:
                last_frame = frame.copy()

            if authorized_seen and not relay_state:
                publish_relay(True)
            elif not authorized_seen and relay_state and (relay_timer is None or not relay_timer.is_alive()):
                publish_relay(False)

            _, buffer = cv2.imencode('.jpg', frame)
            yield (b'--frame\r\n'
                   b'Content-Type: image/jpeg\r\n\r\n' + buffer.tobytes() + b'\r\n')

# =============== WEB UI ===============
HTML_TEMPLATE = '''
<!DOCTYPE html>
<html>
<head>
    <title>Face Recognition Door Lock</title>
    <style>
        body { font-family: Arial; margin: 20px; background: #f4f4f4; }
        h1, h2 { color: #333; }
        table { width: 100%; border-collapse: collapse; margin: 20px 0; }
        th, td { padding: 12px; border: 1px solid #ccc; text-align: left; }
        th { background: #007bff; color: white; }
        button { padding: 8px 16px; margin: 5px; cursor: pointer; }
        .green { background: #28a745; color: white; }
        .red { background: #dc3545; color: white; }
        .blue { background: #007bff; color: white; }
        input, select { padding: 8px; width: 200px; }
        .status { font-weight: bold; color: green; }
        .info-box { background: #e7f3ff; padding: 15px; border-radius: 5px; margin: 10px 0; }
    </style>
</head>
<body>
    <h1>🚪 Face Recognition Door Lock</h1>
    <div class="info-box">
        <strong>Door ID:</strong> {{ door_id }} | <strong>Company ID:</strong> {{ company_id }} | 
    <strong>Source:</strong> {{ template_source }} | <strong>Last Refresh:</strong> <span id="last_refresh">{{ last_refresh }}</span>
    </div>
    
    <img src="/video_feed" width="800" style="border: 3px solid #007bff; border-radius: 10px;"><br><br>

    <h2>📊 Accessed Users (from DB)</h2>
    <button class="blue" onclick="refreshFromDB()">🔄 Refresh from DB</button>
    <div id="users"></div>

    <h2>➕ Enroll New User</h2>
    <input id="newname" placeholder="Full Name">
    <img id="enroll_preview" style="width:160px; height:120px; border:1px solid #ccc; display:none; margin-left:10px; vertical-align:middle;">
    <progress id="enroll_progress" value="0" max="10" style="display:inline-block; width:200px; margin-left:10px;"></progress>
    <button class="blue" onclick="enroll()">Enroll (Live Camera)</button>
    <button class="blue" onclick="document.getElementById('fileupload').click()">Upload Photos</button>
    <input type="file" id="fileupload" multiple style="display:none;" onchange="uploadPhotos()">
    <p id="enrollstatus"></p>

    <script>
        async function loadUsers() {
            let res = await fetch('/api/users');
            let data = await res.json();
            let html = `<table><tr><th>Name</th><th>User ID</th><th>Samples</th><th>Access Count</th><th>Authorized</th><th>Actions</th></tr>`;
            for (let [name, info] of Object.entries(data.users)) {
                let auth = data.authorized.includes(name) ? 'YES' : 'NO';
                let color = data.authorized.includes(name) ? 'green' : 'red';
                let userId = info.userId || '-';
                let accessCount = info.accessCount || 0;
                html += `<tr>
                    <td><b>${name}</b></td>
                    <td>${userId}</td>
                    <td>${info.samples}</td>
                    <td>${accessCount}</td>
                    <td style="color:${color}"><b>${auth}</b></td>
                    <td>
                        <button class="green" onclick="toggleAuth('${name}', true)">Authorize</button>
                        <button class="red" onclick="toggleAuth('${name}', false)">Revoke</button>
                        <button class="red" onclick="deleteUser('${name}')">Delete</button>
                    </td>
                </tr>`;
            }
            html += `</table><p><b>${data.authorized.length}</b> users authorized.</p>`;
            document.getElementById('users').innerHTML = html;
            document.getElementById('last_refresh').innerText = new Date().toLocaleTimeString();
        }

        async function refreshFromDB() {
            let res = await fetch('/api/refresh_db', {method: 'POST'});
            let data = await res.json();
            alert(data.message || "Refreshed!");
            loadUsers();
        }

        async function enroll() {
            let name = document.getElementById('newname').value.trim();
            if (!name) return alert("Enter name");
            document.getElementById('enrollstatus').innerText = "Look at camera... collecting samples...";
            
            let pollId = setInterval(async () => {
                try {
                    let s = await fetch(`/enroll_status/${encodeURIComponent(name)}`);
                    if (s.ok) {
                        let js = await s.json();
                        if (js && js.collected !== undefined) {
                            document.getElementById('enroll_progress').max = js.required || 10;
                            document.getElementById('enroll_progress').value = js.collected || 0;
                        }
                        if (js && js.preview) {
                            let img = document.getElementById('enroll_preview');
                            img.src = js.preview;
                            img.style.display = 'inline-block';
                        }
                        if (js && js.status === 'done') {
                            clearInterval(pollId);
                        }
                    }
                } catch(e) { }
            }, 700);

            let res = await fetch('/enroll', {method: 'POST', headers: {'Content-Type': 'application/json'}, body: JSON.stringify({name})});
            let json = await res.json();
            document.getElementById('enrollstatus').innerText = JSON.stringify(json, null, 2);
            clearInterval(pollId);
            loadUsers();
        }

        async function uploadPhotos() {
            let name = prompt("Enter name for these photos:");
            if (!name) return;
            let files = document.getElementById('fileupload').files;
            let form = new FormData();
            form.append('name', name);
            for (let f of files) form.append('files', f);
            let res = await fetch('/enroll_upload', {method: 'POST', body: form});
            let json = await res.json();
            alert("Upload result: " + JSON.stringify(json));
            loadUsers();
        }

        async function toggleAuth(name, auth) {
            await fetch('/api/authorize', {method: 'POST', headers: {'Content-Type': 'application/json'}, body: JSON.stringify({name, authorize: auth})});
            loadUsers();
        }

        async function deleteUser(name) {
            if (!confirm("Delete " + name + " permanently?")) return;
            await fetch('/api/delete', {method: 'POST', headers: {'Content-Type': 'application/json'}, body: JSON.stringify({name})});
            loadUsers();
        }

        setInterval(loadUsers, 5000);
        loadUsers();
    </script>
</body>
</html>
'''

@app.route('/')
def index():
    origin = "Stored Procedure" if USE_PROCEDURE else "Local File"
    last_refresh_time = time.strftime('%Y-%m-%d %H:%M:%S', time.localtime(last_procedure_load)) if last_procedure_load > 0 else "Never"
    ctx = {
        'door_id': DOOR_ID,
        'company_id': COMPANY_ID,
        'template_source': origin,
        'last_refresh': last_refresh_time,
    }
    return render_template_string(HTML_TEMPLATE, **ctx)

@app.route('/video_feed')
def video_feed():
    return Response(generate_frames(), mimetype='multipart/x-mixed-replace; boundary=frame')

@app.route('/enroll', methods=['POST'])
def enroll():
    data = request.get_json()
    name = data['name'].strip()
    if not name:
        return jsonify({"error": "Name required"}), 400

    required = int(request.args.get('n', MIN_SAMPLES_PER_USER))
    required = max(MIN_SAMPLES_PER_USER, min(MAX_SAMPLES_PER_USER, required))
    embeddings = []

    enroll_status[name] = {"required": required, "collected": 0, "status": "in-progress", "preview": None}
    with mp_face_detection.FaceDetection(min_detection_confidence=0.75) as fd:
        start_time = time.time()
        while len(embeddings) < required and (time.time() - start_time) < 15:
            with last_frame_lock:
                frame = last_frame.copy() if last_frame is not None else None
            if frame is None:
                ret, frame = cap.read()
                if not ret:
                    time.sleep(0.1)
                    continue
            
            rgb = cv2.cvtColor(frame, cv2.COLOR_BGR2RGB)
            results = fd.process(rgb)
            if results.detections:
                detection = max(results.detections, key=lambda d: d.location_data.relative_bounding_box.width)
                bbox = detection.location_data.relative_bounding_box
                h, w, _ = frame.shape
                x1 = max(0, int(bbox.xmin * w) - 40)
                y1 = max(0, int(bbox.ymin * h) - 40)
                x2 = min(w, int((bbox.xmin + bbox.width) * w) + 40)
                y2 = min(h, int((bbox.ymin + bbox.height) * h) + 40)
                crop = frame[y1:y2, x1:x2]
                if min(crop.shape[:2]) > 80:
                    emb = get_embedding(crop)
                    if emb is None:
                        time.sleep(0.2)
                        continue
                    embeddings.append(emb)
                    enroll_status[name]["collected"] = len(embeddings)
                    try:
                        _, b = cv2.imencode('.jpg', crop)
                        enroll_status[name]["preview"] = 'data:image/jpeg;base64,' + base64.b64encode(b.tobytes()).decode('ascii')
                    except:
                        enroll_status[name]["preview"] = None
            time.sleep(0.3)

    if len(embeddings) < 3:
        return jsonify({"error": "Too few face samples detected. Try again in good lighting."}), 400

    with faces_lock:
        if name not in known_faces:
            known_faces[name] = []
        known_faces[name].extend(embeddings)
        if len(known_faces[name]) > 50:
            known_faces[name] = known_faces[name][-50:]
        authorized_users.add(name)
        save_data()
    
    enroll_status[name]["status"] = "done"
    enroll_status[name]["collected"] = len(known_faces[name])

    return jsonify({
        "status": "success",
        "name": name,
        "added": len(embeddings),
        "total_samples": len(known_faces[name])
    })

@app.route('/enroll_upload', methods=['POST'])
def enroll_upload():
    name = request.form.get('name') or (request.get_json() or {}).get('name')
    if not name:
        return jsonify({"error": "Name required"}), 400

    files = request.files.getlist('files')
    new_embeddings = 0

    for f in files:
        try:
            img_data = f.read()
            nparr = np.frombuffer(img_data, np.uint8)
            img = cv2.imdecode(nparr, cv2.IMREAD_COLOR)
            if img is None:
                continue

            with mp_face_detection.FaceDetection(min_detection_confidence=0.7) as fd:
                rgb = cv2.cvtColor(img, cv2.COLOR_BGR2RGB)
                results = fd.process(rgb)
                if not results.detections:
                    continue
                detection = max(results.detections, key=lambda d: d.location_data.relative_bounding_box.width)
                bbox = detection.location_data.relative_bounding_box
                h, w, _ = img.shape
                crop = img[
                    max(0, int(bbox.ymin * h) - 40):min(h, int((bbox.ymin + bbox.height) * h) + 40),
                    max(0, int(bbox.xmin * w) - 40):min(w, int((bbox.xmin + bbox.width) * w) + 40)
                ]
                if min(crop.shape[:2]) < 80:
                    continue

                emb = get_embedding(crop)
                if emb is None:
                    continue
                with faces_lock:
                    if name not in known_faces:
                        known_faces[name] = []
                    known_faces[name].append(emb)
                    if len(known_faces[name]) > 50:
                        known_faces[name] = known_faces[name][-50:]
                    new_embeddings += 1
        except:
            continue

    if new_embeddings == 0:
        return jsonify({"error": "No valid faces found in uploaded images"}), 400

    with faces_lock:
        authorized_users.add(name)
        save_data()

    return jsonify({
        "status": "success",
        "name": name,
        "added_samples": new_embeddings,
        "total": len(known_faces.get(name, []))
    })

@app.route('/api/users')
def api_users():
    with faces_lock:
        users_info = {}
        for name, embs in known_faces.items():
            metadata = user_metadata.get(name, {})
            users_info[name] = {
                'samples': len(embs),
                'userId': metadata.get('userId'),
                'accessCount': metadata.get('accessCount', 0)
            }
        return jsonify({
            "users": users_info,
            "authorized": list(authorized_users)
        })

@app.route('/enroll_status/<name>')
def api_enroll_status(name):
    return jsonify(enroll_status.get(name, {}))

@app.route('/api/authorize', methods=['POST'])
def api_authorize():
    data = request.get_json()
    name = data['name']
    if data['authorize']:
        authorized_users.add(name)
    else:
        authorized_users.discard(name)
    save_data()
    return jsonify({"status": "ok"})

@app.route('/api/delete', methods=['POST'])
def api_delete():
    name = request.get_json()['name']
    with faces_lock:
        known_faces.pop(name, None)
        user_metadata.pop(name, None)
        authorized_users.discard(name)
    save_data()
    return jsonify({"status": "deleted"})

@app.route('/api/refresh_db', methods=['POST'])
def api_refresh_db():
    """Manual refresh from stored procedure"""
    if not USE_PROCEDURE:
        return jsonify({"error": "Stored procedure mode disabled"}), 400
    
    load_from_procedure()
    return jsonify({
        "status": "success",
        "message": f"Refreshed from DB. Loaded {len(known_faces)} users.",
        "users": len(known_faces)
    })

if __name__ == '__main__':
    print("=" * 60)
    print("Face Recognition Door System with Stored Procedure")
    print("=" * 60)
    print(f"Door ID: {DOOR_ID}")
    print(f"Company ID: {COMPANY_ID}")
    print(f"DB Host: {DB_CFG['host']}:{DB_CFG['port']}")
    print(f"Use Procedure: {USE_PROCEDURE}")
    print(f"Auto-refresh interval: {PROCEDURE_REFRESH_INTERVAL}s")
    print("=" * 60)
    
    connect_mqtt()
    app.run(host='0.0.0.0', port=5000, threaded=True)
