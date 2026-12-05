// Read-only Tiramisu tools for Pi. The installer supplies the local server and schemas.
import { execFile } from "node:child_process";

const server = __TIRAMISU_COMMAND__;
const tools = __TIRAMISU_TOOLS__;

function invoke(name, args, signal) {
  const messages = [
    { id: 1, method: "initialize", params: {
      protocolVersion: "2025-03-26", capabilities: {}, clientInfo: { name: "pi-tiramisu", version: "1" }
    } },
    { method: "notifications/initialized" },
    { id: 2, method: "tools/call", params: { name, arguments: args } }
  ];
  return new Promise((resolve, reject) => {
    const child = execFile(server[0], server.slice(1), {
      timeout: 20000, maxBuffer: 512 * 1024, signal
    }, (error, stdout) => {
      if (error) return reject(new Error("Tiramisu MCP did not complete the request."));
      try {
        const replies = stdout.trim().split("\n").map(line => JSON.parse(line));
        const response = replies.find(reply => reply.id === 2);
        if (!response?.result || response.result.isError)
          throw new Error(response?.result?.content?.[0]?.text || "Tiramisu MCP returned an error.");
        resolve({ content: response.result.content, details: {} });
      } catch (failure) {
        reject(failure);
      }
    });
    child.stdin.on("error", reject);
    child.stdin.end(messages.map(msg => JSON.stringify({ jsonrpc: "2.0", ...msg })).join("\n") + "\n");
  });
}

export default function setup(pi) {
  for (const tool of tools) {
    pi.registerTool({
      name: "tiramisu_" + tool.name, label: "Tiramisu · " + tool.name,
      description: tool.description, parameters: tool.parameters,
      execute: (_id, args, signal) => invoke(tool.name, args, signal)
    });
  }
}
