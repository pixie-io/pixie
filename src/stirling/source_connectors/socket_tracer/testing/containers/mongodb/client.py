# Copyright 2018- The Pixie Authors.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
#
# SPDX-License-Identifier: Apache-2.0

import socket
import struct
import zlib

import pymongo

print("Starting MongoDB client")

client = pymongo.MongoClient("mongodb://localhost:27017/?timeoutMS=2000")

db = client["db"]
collection = db["name"]

# Insert document
doc = {"name": "foo"}
collection.insert_one(doc)

# Find document
collection.find_one()

# Update document
new_doc = {"$set": {"name": "bar"}}
resp = collection.update_one(doc, new_doc)

# Find updated document
resp = collection.find_one()

# Delete document
resp = collection.delete_one({"name": "bar"})
client.close()

# Exercise OP_COMPRESSED (zlib) wire traffic.
compressed_client = pymongo.MongoClient(
    "mongodb://localhost:27017/?timeoutMS=2000&compressors=zlib&zlibCompressionLevel=6"
)
compressed_db = compressed_client["compressed_db"]
compressed_collection = compressed_db["items"]
compressed_collection.insert_one({"name": "zlib_item", "payload": "x" * 256})
compressed_collection.find_one({"name": "zlib_item"})
compressed_db.command("ping")
compressed_client.close()

# Exercise a malformed OP_COMPRESSED (opCode=2012, originalOpcode=2013, compressorId=2) frame
# with declared uncompressedSize (8192) mismatching a truncated inner OP_MSG payload.
with socket.create_connection(("127.0.0.1", 27017), timeout=2.0) as sock:
    inner_op_msg = struct.pack("<IBi", 0, 0, 2048) + b"\x10hello\x00\x01\x00\x00\x00\x00"
    comp_payload = zlib.compress(inner_op_msg)
    comp_body = struct.pack("<iiB", 2013, 8192, 2) + comp_payload
    msg_header = struct.pack("<iiii", 16 + len(comp_body), 7777, 0, 2012)
    sock.sendall(msg_header + comp_body)
    try:
        sock.recv(4096)
    except OSError:
        pass
