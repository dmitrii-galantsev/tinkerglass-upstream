import { execFileSync } from "node:child_process";
import { readFileSync } from "node:fs";

const text = execFileSync("git", ["stripspace", "--strip-comments"], {
  input: readFileSync(process.argv[2]),
  encoding: "utf8",
});
const [subject] = text.split("\n");
if (!subject || [...subject].length > 72 || subject.endsWith(".")) {
  console.error("Use a nonempty commit subject of at most 72 characters without a trailing period.");
  process.exitCode = 1;
}
if (/^Co-authored-by:/im.test(text)) {
  console.error("Remove the co-author trailer.");
  process.exitCode = 1;
}
