import { envValue } from "./lib.ts";

export const TASK_SLUG = "w17-proof-sum";
export const TASK_VERSION = 1;
export const TASK_TOPIC = "w17-proof";
export const PROOF_EMAIL = "w17-proof-learner@example.com";
export const PROOF_DISPLAY_NAME = "Wave 17 Proof Learner";
export const PRINCIPAL_ID = "018f0000-0000-7000-8000-000000000001";
export const CERTIFICATION_ID = "018f0000-0000-7000-8000-000000000002";
export const VISIBILITY_GRANT_ID = "018f0000-0000-7000-8000-000000000003";
export const DEFAULT_PROOF_PASSWORD = "w17-proof-password";
export const TASK_ARCHIVE_KEY = `tasks/${TASK_SLUG}/v${TASK_VERSION}/archive.tar`;
export const TASK_LANGUAGES = ["cpp20", "python3_cpython", "java_lts", "rust"];
export const TASK_INPUT = "12 30\n";
export const TASK_ANSWER = "42\n";
export const TASK_STATEMENT = "<p>Read two integers and print their sum.</p>";
export const TASK_TITLE = "Wave 17 proof sum";

export function proofPassword(): string {
  const override = process.env.CMS_PROOF_PASSWORD;
  return override === undefined || override === "" ? DEFAULT_PROOF_PASSWORD : override;
}

export function taskBucket(): string {
  const value = process.env.CMS_PROOF_TASK_BUCKET;
  if (value !== undefined && value !== "") {
    return value;
  }
  return envValue("GARAGE_BUCKET", "cms-learn");
}
