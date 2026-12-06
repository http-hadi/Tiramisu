import { listFeedback } from './feedback.mjs';

const [inbox, category] = process.argv.slice(2);
if (!inbox || !['feature', 'bug'].includes(category)) {
  process.stderr.write('Usage: node list-feedback.mjs <private-inbox> <feature|bug>\n');
  process.exitCode = 2;
} else {
  for (const report of await listFeedback(inbox, category)) {
    process.stdout.write(JSON.stringify(report) + '\n');
  }
}
