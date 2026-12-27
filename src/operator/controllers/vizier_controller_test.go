/*
 * Copyright 2018- The Pixie Authors.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

package controllers

import (
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
	v1 "k8s.io/api/core/v1"
	"k8s.io/apimachinery/pkg/api/resource"
	"k8s.io/apimachinery/pkg/apis/meta/v1/unstructured"

	"px.dev/pixie/src/operator/apis/px.dev/v1alpha1"
	"px.dev/pixie/src/utils/shared/k8s"
)

func TestUpdateResourceConfiguration_UnstructuredDeepCopy(t *testing.T) {
	newWorkload := func(kind string, existingTolerations []interface{}) *k8s.Resource {
		podSpec := map[string]interface{}{
			"containers": []interface{}{
				map[string]interface{}{
					"name":  "vizier-pem",
					"image": "vizier-pem:test",
				},
			},
		}
		if existingTolerations != nil {
			podSpec["tolerations"] = existingTolerations
		}
		return &k8s.Resource{
			Object: &unstructured.Unstructured{
				Object: map[string]interface{}{
					"apiVersion": "apps/v1",
					"kind":       kind,
					"metadata": map[string]interface{}{
						"name":      "vizier-pem",
						"namespace": "pl",
					},
					"spec": map[string]interface{}{
						"template": map[string]interface{}{
							"metadata": map[string]interface{}{},
							"spec":     podSpec,
						},
					},
				},
			},
		}
	}

	t.Run("daemonset with nil tolerations writes untyped nil matching legacy JSON", func(t *testing.T) {
		existing := []interface{}{
			map[string]interface{}{"operator": "Exists"},
		}
		res := newWorkload("DaemonSet", existing)
		vz := &v1alpha1.Vizier{
			Spec: v1alpha1.VizierSpec{
				Pod: &v1alpha1.PodPolicy{
					Labels:       map[string]string{"app.kubernetes.io/part-of": "pixie"},
					Annotations:  map[string]string{"example.com/anno": "val"},
					NodeSelector: map[string]string{"kubernetes.io/os": "linux"},
					Tolerations:  nil,
					Resources: v1.ResourceRequirements{
						Requests: v1.ResourceList{
							v1.ResourceMemory: resource.MustParse("256Mi"),
						},
					},
					SecurityContext: &v1alpha1.PodSecurityContext{
						Enabled:    true,
						FSGroup:    1000,
						RunAsUser:  1001,
						RunAsGroup: 1002,
					},
				},
			},
		}

		require.NoError(t, updateResourceConfiguration(res, vz))

		podSpec, found, err := unstructured.NestedMap(res.Object.Object, "spec", "template", "spec")
		require.NoError(t, err)
		require.True(t, found)
		rawTol, hasTol := podSpec["tolerations"]
		require.True(t, hasTol, "tolerations key should remain present with untyped nil")
		assert.Nil(t, rawTol, "tolerations must be untyped nil rather than typed ([]v1.Toleration)(nil)")

		var cloned *unstructured.Unstructured
		require.NotPanics(t, func() {
			cloned = res.Object.DeepCopy()
		})

		gotJSON, err := cloned.MarshalJSON()
		require.NoError(t, err)
		assert.Contains(t, string(gotJSON), `"tolerations":null`)

		// Verify byte-for-byte parity with legacy typed ([]v1.Toleration)(nil) JSON output.
		legacy := res.Object.DeepCopy()
		legacyTmpl := legacy.Object["spec"].(map[string]interface{})["template"].(map[string]interface{})
		legacySpec := legacyTmpl["spec"].(map[string]interface{})
		legacySpec["tolerations"] = ([]v1.Toleration)(nil)
		legacyJSON, err := legacy.MarshalJSON()
		require.NoError(t, err)
		assert.Equal(t, legacyJSON, gotJSON)

		gotLabels, found, err := unstructured.NestedStringMap(cloned.Object, "metadata", "labels")
		require.NoError(t, err)
		require.True(t, found)
		assert.Equal(t, "pixie", gotLabels["app.kubernetes.io/part-of"])

		gotAnnos, found, err := unstructured.NestedStringMap(cloned.Object, "spec", "template", "metadata", "annotations")
		require.NoError(t, err)
		require.True(t, found)
		assert.Equal(t, "val", gotAnnos["example.com/anno"])

		_, found, err = unstructured.NestedStringMap(cloned.Object, "spec", "template", "spec", "nodeSelector")
		require.NoError(t, err)
		assert.False(t, found, "DaemonSet is in nodeSelectorExcludedKinds")

		gotSC, found, err := unstructured.NestedMap(cloned.Object, "spec", "template", "spec", "securityContext")
		require.NoError(t, err)
		require.True(t, found)
		assert.Equal(t, int64(1000), gotSC["fsGroup"])
		assert.Equal(t, int64(1001), gotSC["runAsUser"])
		assert.Equal(t, int64(1002), gotSC["runAsGroup"])
	})

	t.Run("deployment with non-empty tolerations converts to unstructured and deep copies", func(t *testing.T) {
		tolerationSeconds := int64(300)
		res := newWorkload("Deployment", nil)
		vz := &v1alpha1.Vizier{
			Spec: v1alpha1.VizierSpec{
				Pod: &v1alpha1.PodPolicy{
					Labels:       map[string]string{"env": "test"},
					Annotations:  map[string]string{"note": "custom"},
					NodeSelector: map[string]string{"node-role": "worker"},
					Tolerations: []v1.Toleration{
						{
							Key:               "dedicated",
							Operator:          v1.TolerationOpEqual,
							Value:             "observability",
							Effect:            v1.TaintEffectNoSchedule,
							TolerationSeconds: &tolerationSeconds,
						},
						{
							Operator: v1.TolerationOpExists,
						},
					},
					Resources: v1.ResourceRequirements{
						Limits: v1.ResourceList{
							v1.ResourceCPU: resource.MustParse("500m"),
						},
					},
					SecurityContext: &v1alpha1.PodSecurityContext{
						Enabled:    true,
						FSGroup:    2000,
						RunAsUser:  2001,
						RunAsGroup: 2002,
					},
				},
			},
		}

		require.NoError(t, updateResourceConfiguration(res, vz))

		var cloned *unstructured.Unstructured
		require.NotPanics(t, func() {
			cloned = res.Object.DeepCopy()
		})

		gotNS, found, err := unstructured.NestedStringMap(cloned.Object, "spec", "template", "spec", "nodeSelector")
		require.NoError(t, err)
		require.True(t, found)
		assert.Equal(t, "worker", gotNS["node-role"])

		gotTolerations, found, err := unstructured.NestedSlice(cloned.Object, "spec", "template", "spec", "tolerations")
		require.NoError(t, err)
		require.True(t, found)
		require.Len(t, gotTolerations, 2)

		first, ok := gotTolerations[0].(map[string]interface{})
		require.True(t, ok)
		assert.Equal(t, "dedicated", first["key"])
		assert.Equal(t, "Equal", first["operator"])
		assert.Equal(t, "observability", first["value"])
		assert.Equal(t, "NoSchedule", first["effect"])
		assert.Equal(t, int64(300), first["tolerationSeconds"])

		second, ok := gotTolerations[1].(map[string]interface{})
		require.True(t, ok)
		assert.Equal(t, "Exists", second["operator"])
	})
}
