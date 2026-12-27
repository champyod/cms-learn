import http from 'k6/http';
import { check } from 'k6';
import { Rate, Trend } from 'k6/metrics';

const baseUrl = __ENV.BASE_URL;
const token = __ENV.TOKEN;
const taskSlug = __ENV.TASK_ID;
const vus = Number(__ENV.VUS || 100);
const duration = __ENV.DURATION || '30m';

const submitAckDuration = new Trend('submit_ack_duration', true);
const requestErrors = new Rate('request_errors');

const source = 'int main() { return 0; }\n';

export const options = {
  scenarios: {
    submit: {
      executor: 'constant-vus',
      vus,
      duration,
      exec: 'submit',
    },
  },
  thresholds: {
    'submit_ack_duration': ['p(99)<=250'],
    'http_req_failed': ['rate<0.001'],
    'request_errors': ['rate<0.001'],
  },
};

export function setup() {
  if (!baseUrl || !token || !taskSlug) {
    throw new Error('BASE_URL, TOKEN and TASK_ID are required to run the submit benchmark');
  }
  return { baseUrl, token, taskSlug };
}

export function submit(data) {
  const payload = JSON.stringify({
    task_slug: data.taskSlug,
    language: 'cpp20',
    source,
  });
  const started = Date.now();
  const response = http.post(`${data.baseUrl}/api/v1/submissions`, payload, {
    headers: {
      Authorization: `Bearer ${data.token}`,
      'Content-Type': 'application/json',
      Accept: 'application/json',
    },
    tags: { endpoint: 'submit_ack' },
  });
  submitAckDuration.add(Date.now() - started);
  const ok = check(response, {
    'submit acknowledged': (res) => res.status === 201 || res.status === 202,
  });
  requestErrors.add(!ok);
}

export default function () {
  submit({ baseUrl, token, taskSlug });
}
